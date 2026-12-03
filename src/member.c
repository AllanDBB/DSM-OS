#include "internal.h"
#include <arpa/inet.h>
#include <netinet/in.h>

static pthread_t conn_t_, hb_t_;
static int hb_fd[DSM_MAX_NODES];
static uint32_t said_goodbye[DSM_MAX_NODES];   /* incarnation de cada nodo que se despidió con GOODBYE */

static void hello_hton(hello_t *h) {
    h->proto_ver = htons(h->proto_ver); h->incarnation = htonl(h->incarnation); h->cfg_crc = htonl(h->cfg_crc);
    h->page_size = htonl(h->page_size); h->mem_pages = htonl(h->mem_pages); h->free_pages = htonl(h->free_pages);
    h->port_data = htons(h->port_data); h->port_hb = htons(h->port_hb); h->port_ctl = htons(h->port_ctl);
    h->port_http = htons(h->port_http); h->pid = htonl(h->pid);
}
static void hello_ntoh(hello_t *h) { hello_hton(h); }   /* involución */

static void hello_fill(hello_t *h) {
    memset(h, 0, sizeof *h); h->node_id = G.self; h->arch = 1; h->proto_ver = DSM_PROTO_VER;
    h->incarnation = G.incarnation; h->cfg_crc = G.cfg_crc; h->page_size = G.cfg.page_size;
    h->mem_pages = G.S; h->free_pages = __atomic_load_n(&G.free_pages, __ATOMIC_RELAXED);
    h->ip4 = G.cfg.nodes[G.self].ip4; h->port_data = cfg_port(&G.cfg, 0, G.self); h->port_hb = cfg_port(&G.cfg, 1, G.self);
    h->port_ctl = cfg_port(&G.cfg, 2, G.self); h->port_http = cfg_port(&G.cfg, 3, G.self); h->pid = getpid();
    hello_hton(h);
}

/* crashed = 1: cayó sin despedirse (DOWN o reinició); 0: salió con GOODBYE */
void member_notify_down(int node, int crashed) {          /* gpn lleva el pid del proceso que cayó: solo se libera lo suyo */
    msg_t *m = calloc(1, sizeof *m); m->h.type = M_NODE_DOWN; m->h.src = node; m->h.dst = G.self; m->h.status = (int16_t)crashed;
    m->h.gpn = (uint64_t)(uint32_t)G.peers[node].pid; inbound_push(m);
}
int peer_state(int n) { pthread_mutex_lock(&G.peer_mu); int s = G.peers[n].state; pthread_mutex_unlock(&G.peer_mu); return s; }

static void set_state(int n, int st, const char *why) {          /* con peer_mu tomado */
    if (G.peers[n].state != st) {
        static const char *nm[] = {"OFFLINE", "JOINING", "ONLINE", "SUSPECT", "DOWN"};
        LOG(1, "nodo %d: %s -> %s (%s)", n, nm[G.peers[n].state], nm[st], why); G.peers[n].state = st;
        if (st == ND_DOWN || st == ND_OFFLINE) member_notify_down(n, st == ND_DOWN && said_goodbye[n] != G.peers[n].incarnation); }       /* el pager libera lo que dependía de ese nodo */
}

/* ONLINE exige ambas direcciones: HELLO recibido (bit 1) y canal de salida listo (bit 2) */
static void update_state(int n, const char *why) {            /* con peer_mu tomado */
    node_info_t *p = &G.peers[n];
    if ((p->rsvd & 3) == 3) set_state(n, ND_ONLINE, why);
    else if (p->state == ND_OFFLINE || p->state == ND_DOWN) { if (p->rsvd & 3) set_state(n, ND_JOINING, why); }
}

/* Canales de datos. Cada socket lo cierra solo su hilo lector; los demás solo hacen shutdown().
   tx_owner: socket de salida que hoy cuenta para el bit 2; rx_fd: socket entrante que trajo el HELLO (bit 1). */
static int tx_owner[DSM_MAX_NODES], rx_fd[DSM_MAX_NODES];
static void drop_tx_locked(int j) {                              /* con tx_mu[j] tomado */
    if (G.peers[j].fd_tx >= 0) { shutdown(G.peers[j].fd_tx, SHUT_RDWR); G.peers[j].fd_tx = -1; }
}

void member_on_hello(int fd, msg_t *m) {
    int src = m->h.src; hello_t h;
    if (m->h.length != sizeof h || src >= (int)G.cfg.n_nodes || src == G.self) { LOG(0, "HELLO inválido de nodo %d", src); return; }
    memcpy(&h, m->pl, sizeof h); hello_ntoh(&h);
    int err = 0;
    if (h.proto_ver != DSM_PROTO_VER) err = DSM_E_VERSION;
    else if (h.cfg_crc != G.cfg_crc || h.page_size != G.cfg.page_size) err = DSM_E_CONFIG;
    if (err) {
        LOG(0, "se rechaza al nodo %d: %s (crc local %08x, remoto %08x)", src, dsm_strerror(err), G.cfg_crc, h.cfg_crc);
        msg_hdr_t eh = {.magic = DSM_PROTO_MAGIC, .version = DSM_PROTO_VER, .type = M_ERROR, .src = G.self, .dst = src, .status = err};
        wire_send(fd, &eh, NULL, 0); return;
    }
    pthread_mutex_lock(&G.peer_mu);
    node_info_t *p = &G.peers[src];
    if (p->incarnation && p->incarnation != h.incarnation) {
        LOG(1, "nodo %d reinició (incarnation %u -> %u)", src, p->incarnation, h.incarnation);
        /* un proceso nuevo con el mismo número: lo que se sabía del anterior ya no vale (si no se despidió, se limpia como caída) */
        if (p->state != ND_OFFLINE && p->state != ND_DOWN && said_goodbye[src] != p->incarnation)
            set_state(src, ND_DOWN, "proceso nuevo sin despedida del anterior");
        p->rsvd &= ~1u; rx_fd[src] = -1;                         /* el canal entrante del proceso viejo ya no cuenta */
        if (m->h.type == M_HELLO) {                              /* nuestro canal de salida apuntaba al proceso viejo: se rehace */
            p->rsvd &= ~2u;
            pthread_mutex_lock(&G.tx_mu[src]); drop_tx_locked(src); tx_owner[src] = -1; pthread_mutex_unlock(&G.tx_mu[src]);
        }
    }
    p->incarnation = h.incarnation; p->mem_pages = h.mem_pages; p->free_pages = h.free_pages; p->pid = h.pid;
    p->last_hb_ms = now_ms(); if (m->h.type == M_HELLO) { p->rsvd |= 1; rx_fd[src] = fd; }
    update_state(src, m->h.type == M_HELLO ? "HELLO" : "HELLO_ACK");
    pthread_mutex_unlock(&G.peer_mu);
    if (m->h.type == M_HELLO) {                                  /* HELLO_ACK por el mismo socket */
        hello_t a; hello_fill(&a);
        msg_hdr_t ah = {.magic = DSM_PROTO_MAGIC, .version = DSM_PROTO_VER, .type = M_HELLO_ACK, .src = G.self, .dst = src, .length = sizeof a};
        wire_send(fd, &ah, &a, sizeof a);
    }
}

void member_on_hb(msg_t *m) {
    heartbeat_t h; int src = m->h.src;
    if (m->h.type != M_HEARTBEAT || m->h.length != sizeof h || src >= (int)G.cfg.n_nodes || src == G.self) return;
    memcpy(&h, m->pl, sizeof h);
    pthread_mutex_lock(&G.peer_mu); node_info_t *p = &G.peers[src];
    if (p->state != ND_DOWN && p->state != ND_OFFLINE) {
        p->last_hb_ms = now_ms(); p->last_hb_seq = ntohl(h.seq); p->free_pages = ntohl(h.free_pages); p->resident_pages = ntohl(h.resident_pages);
        if (p->state == ND_SUSPECT && (p->rsvd & 3) == 3) set_state(src, ND_ONLINE, "heartbeat recuperado");
    }
    pthread_mutex_unlock(&G.peer_mu);
}

void member_on_goodbye(int src) {
    LOG(1, "nodo %d anuncia GOODBYE", src);
    pthread_mutex_lock(&G.peer_mu); said_goodbye[src] = G.peers[src].incarnation; rx_fd[src] = -1;
    G.peers[src].rsvd = 0; set_state(src, ND_OFFLINE, "GOODBYE");
    pthread_mutex_lock(&G.tx_mu[src]); drop_tx_locked(src); tx_owner[src] = -1; pthread_mutex_unlock(&G.tx_mu[src]);
    pthread_mutex_unlock(&G.peer_mu);
}

void member_tx_closed(int node, int fd) {        /* se cerró un canal de salida (lo llama su hilo lector) */
    pthread_mutex_lock(&G.tx_mu[node]);
    if (G.peers[node].fd_tx == fd) G.peers[node].fd_tx = -1;
    int mine = tx_owner[node] == fd; if (mine) tx_owner[node] = -1;
    pthread_mutex_unlock(&G.tx_mu[node]);
    if (!mine || !G.running) return;
    pthread_mutex_lock(&G.peer_mu); G.peers[node].rsvd &= ~2u;
    if (G.peers[node].state == ND_ONLINE) set_state(node, ND_SUSPECT, "canal de salida cerrado");
    pthread_mutex_unlock(&G.peer_mu);
}

void member_rx_closed(int node, int fd) {        /* se cerró el canal entrante que trajo el HELLO */
    pthread_mutex_lock(&G.peer_mu);
    if (rx_fd[node] == fd) {
        rx_fd[node] = -1; G.peers[node].rsvd &= ~1u;
        if (G.running && G.peers[node].state == ND_ONLINE) set_state(node, ND_SUSPECT, "conexión de datos perdida");
    }
    pthread_mutex_unlock(&G.peer_mu);
}

static void sleep_ms(int ms) { struct timespec t = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&t, NULL); }

static void *connector_thread(void *arg) {
    (void)arg;
    while (G.running) {
        for (uint32_t j = 0; j < G.cfg.n_nodes && G.running; j++) {
            if ((int)j == G.self) continue;
            pthread_mutex_lock(&G.tx_mu[j]); int have = G.peers[j].fd_tx >= 0; pthread_mutex_unlock(&G.tx_mu[j]);
            if (have) continue;
            int fd = net_connect(G.cfg.nodes[j].ip4, cfg_port(&G.cfg, 0, j), G.cfg.connect_timeout_ms);
            if (fd < 0) continue;
            hello_t h; hello_fill(&h);
            msg_hdr_t hh = {.magic = DSM_PROTO_MAGIC, .version = DSM_PROTO_VER, .type = M_HELLO, .src = G.self, .dst = j, .length = sizeof h};
            if (wire_send(fd, &hh, &h, sizeof h)) { close(fd); continue; }
            pthread_mutex_lock(&G.peer_mu);
            pthread_mutex_lock(&G.tx_mu[j]); G.peers[j].fd_tx = fd; tx_owner[j] = fd; pthread_mutex_unlock(&G.tx_mu[j]);
            G.peers[j].rsvd |= 2; update_state(j, "canal de salida listo"); pthread_mutex_unlock(&G.peer_mu);
            net_spawn_reader(fd, 0, (int)j);   /* recibe HELLO_ACK / ERROR por el mismo socket; es quien lo cierra */
        }
        sleep_ms(G.cfg.rejoin_retry_ms);
    }
    return NULL;
}

static uint32_t resident_count(void) {
    uint32_t n = 0; uint64_t lo = (uint64_t)G.self * G.S, hi = lo + G.S;
    for (uint64_t g = 0; g < G.total_pages; g++) if ((g < lo || g >= hi) && (G.pt[g].state == PS_S || G.pt[g].state == PS_M)) n++;
    return n;
}

static void *hb_thread(void *arg) {
    (void)arg; uint32_t seq = 0;
    while (G.running) {
        seq++; uint32_t res = resident_count();
        for (uint32_t j = 0; j < G.cfg.n_nodes; j++) {
            if ((int)j == G.self) continue;
            if (hb_fd[j] < 0) hb_fd[j] = net_connect(G.cfg.nodes[j].ip4, cfg_port(&G.cfg, 1, j), 300);
            if (hb_fd[j] < 0) continue;
            heartbeat_t h = {.incarnation = htonl(G.incarnation), .seq = htonl(seq), .free_pages = htonl(__atomic_load_n(&G.free_pages, __ATOMIC_RELAXED)),
                             .resident_pages = htonl(res), .load_permille = 0, .ts_ms = 0};
            msg_hdr_t hh = {.magic = DSM_PROTO_MAGIC, .version = DSM_PROTO_VER, .type = M_HEARTBEAT, .src = G.self, .dst = j, .length = sizeof h};
            if (wire_send(hb_fd[j], &hh, &h, sizeof h)) { close(hb_fd[j]); hb_fd[j] = -1; }
        }
        uint64_t now = now_ms();
        pthread_mutex_lock(&G.peer_mu);
        for (uint32_t j = 0; j < G.cfg.n_nodes; j++) {
            if ((int)j == G.self) continue;
            node_info_t *p = &G.peers[j];
            if (p->state != ND_ONLINE && p->state != ND_SUSPECT) continue;
            uint64_t age = now - p->last_hb_ms;
            if (age > G.cfg.hb_timeout_ms) { set_state(j, ND_DOWN, "sin heartbeat"); }
            else if (age > 2u * G.cfg.hb_interval_ms && p->state == ND_ONLINE) set_state(j, ND_SUSPECT, "heartbeat tardío");
        }
        pthread_mutex_unlock(&G.peer_mu);
        for (uint32_t j = 0; j < G.cfg.n_nodes; j++)     /* nodo DOWN: se cierra el canal de datos para reintentar luego */
            if ((int)j != G.self && peer_state(j) == ND_DOWN) { pthread_mutex_lock(&G.tx_mu[j]); drop_tx_locked(j); pthread_mutex_unlock(&G.tx_mu[j]); }
        sleep_ms(G.cfg.hb_interval_ms);
    }
    return NULL;
}

int member_init(void) {            /* antes de net_start: los hilos de red ya pueden recibir HELLO */
    pthread_mutex_init(&G.peer_mu, NULL);
    for (int i = 0; i < DSM_MAX_NODES; i++) {
        pthread_mutex_init(&G.tx_mu[i], NULL); hb_fd[i] = -1; tx_owner[i] = rx_fd[i] = -1;
        node_info_t *p = &G.peers[i]; memset(p, 0, sizeof *p); p->node_id = i; p->fd_tx = -1; p->fd_hb_tx = -1; p->state = ND_OFFLINE;
        p->ip4 = G.cfg.nodes[i].ip4; p->port_data = cfg_port(&G.cfg, 0, i); p->port_hb = cfg_port(&G.cfg, 1, i);
        p->port_ctl = cfg_port(&G.cfg, 2, i); p->port_http = cfg_port(&G.cfg, 3, i);
    }
    G.peers[G.self].state = ND_ONLINE; G.peers[G.self].mem_pages = G.S; G.peers[G.self].pid = getpid();
    return 0;
}

int member_start(void) {
    pthread_create(&conn_t_, NULL, connector_thread, NULL); pthread_create(&hb_t_, NULL, hb_thread, NULL);
    return 0;
}

void member_stop(void) {
    for (uint32_t j = 0; j < G.cfg.n_nodes; j++) if ((int)j != G.self) net_send(j, M_GOODBYE, 0, 0, 0, 0, NULL, 0);
    G.running = 0; pthread_join(conn_t_, NULL); pthread_join(hb_t_, NULL);
    for (uint32_t j = 0; j < G.cfg.n_nodes; j++) {
        if (hb_fd[j] >= 0) close(hb_fd[j]);
        pthread_mutex_lock(&G.tx_mu[j]); drop_tx_locked(j); pthread_mutex_unlock(&G.tx_mu[j]);
    }
}
