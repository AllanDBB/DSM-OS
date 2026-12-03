#include "internal.h"
#include <sys/socket.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <fcntl.h>

sem_t pager_sem;
static pthread_mutex_t in_mu = PTHREAD_MUTEX_INITIALIZER;
static msg_t *in_head, *in_tail;

/* ---------- cola de entrada ---------- */
void inbound_push(msg_t *m) {
    m->next = NULL; pthread_mutex_lock(&in_mu);
    if (in_tail) in_tail->next = m; else in_head = m; in_tail = m;
    pthread_mutex_unlock(&in_mu); sem_post(&pager_sem);
}
msg_t *inbound_pop(void) {
    pthread_mutex_lock(&in_mu); msg_t *m = in_head;
    if (m) { in_head = m->next; if (!in_head) in_tail = NULL; }
    pthread_mutex_unlock(&in_mu); return m;
}
int inbound_pop_peek(void) { pthread_mutex_lock(&in_mu); int n = in_head != NULL; pthread_mutex_unlock(&in_mu); return n; }
void msg_free(msg_t *m) { if (m) { free(m->pl); free(m); } }

uint32_t next_txn(void) { static _Atomic uint32_t t = 1; uint32_t v = atomic_fetch_add(&t, 1); return v ? v : atomic_fetch_add(&t, 1); }

/* ---------- formato en el cable ---------- */
static void hdr_to_wire(const msg_hdr_t *h, msg_hdr_t *w) {
    w->magic = htonl(h->magic); w->version = h->version; w->type = h->type; w->src = h->src; w->dst = h->dst;
    w->length = htonl(h->length); w->txn_id = htonl(h->txn_id);
    w->gpn = ((uint64_t)htonl((uint32_t)h->gpn) << 32) | htonl((uint32_t)(h->gpn >> 32));
    w->flags = htons(h->flags); w->status = htons(h->status); w->crc32 = htonl(h->crc32);
}
static void hdr_from_wire(const msg_hdr_t *w, msg_hdr_t *h) {
    h->magic = ntohl(w->magic); h->version = w->version; h->type = w->type; h->src = w->src; h->dst = w->dst;
    h->length = ntohl(w->length); h->txn_id = ntohl(w->txn_id);
    h->gpn = ((uint64_t)ntohl((uint32_t)w->gpn) << 32) | ntohl((uint32_t)(w->gpn >> 32));
    h->flags = ntohs(w->flags); h->status = ntohs(w->status); h->crc32 = ntohl(w->crc32);
}

static int send_all(int fd, struct iovec *iov, int n) {
    while (n > 0) {
        struct msghdr mh = {.msg_iov = iov, .msg_iovlen = n};
        ssize_t r = sendmsg(fd, &mh, MSG_NOSIGNAL);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        while (n > 0 && (size_t)r >= iov->iov_len) { r -= iov->iov_len; iov++; n--; }
        if (n > 0) { iov->iov_base = (char *)iov->iov_base + r; iov->iov_len -= r; }
    }
    return 0;
}
int wire_send(int fd, const msg_hdr_t *h, const void *pl, uint32_t len) {
    msg_hdr_t w; hdr_to_wire(h, &w);
    struct iovec iov[2] = {{&w, sizeof w}, {(void *)pl, len}};
    int r = send_all(fd, iov, len ? 2 : 1);
    if (r == 0) { ST_ADD(msgs_tx, 1); ST_ADD(bytes_tx, sizeof w + len); }
    return r;
}
static int read_full(int fd, void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) { ssize_t r = recv(fd, p, n, 0); if (r == 0) return -1; if (r < 0) { if (errno == EINTR) continue; return -1; } p += r; n -= r; }
    return 0;
}
/* lee un mensaje completo; devuelve NULL en EOF/error */
msg_t *wire_recv(int fd) {
    msg_hdr_t w; if (read_full(fd, &w, sizeof w)) return NULL;
    msg_t *m = calloc(1, sizeof *m); hdr_from_wire(&w, &m->h);
    if (m->h.magic != DSM_PROTO_MAGIC || m->h.version != DSM_PROTO_VER || m->h.length > G.cfg.max_msg) {
        LOG(0, "mensaje inválido (magic=%08x ver=%u len=%u): se cierra la conexión", m->h.magic, m->h.version, m->h.length);
        free(m); return NULL; }
    if (m->h.length) { m->pl = malloc(m->h.length); if (read_full(fd, m->pl, m->h.length)) { msg_free(m); return NULL; } }
    ST_ADD(msgs_rx, 1); ST_ADD(bytes_rx, sizeof w + m->h.length);
    return m;
}

int net_send(int dst, uint8_t type, uint64_t gpn, uint32_t txn, uint16_t flags, int16_t status, const void *pl, uint32_t len) {
    msg_hdr_t h = {.magic = DSM_PROTO_MAGIC, .version = DSM_PROTO_VER, .type = type, .src = G.self, .dst = dst,
                   .length = len, .txn_id = txn, .gpn = gpn, .flags = flags, .status = status};
    if (dst == G.self) {                           /* mensaje local: se entrega por la cola */
        msg_t *m = calloc(1, sizeof *m); m->h = h; if (len) { m->pl = malloc(len); memcpy(m->pl, pl, len); }
        inbound_push(m); return 0;
    }
    if (dst < 0 || dst >= DSM_MAX_NODES) return DSM_E_INVAL;
    pthread_mutex_lock(&G.tx_mu[dst]);
    int fd = G.peers[dst].fd_tx, r = DSM_E_NODE_DOWN;
    if (fd >= 0) { if (wire_send(fd, &h, pl, len) == 0) r = 0; else { shutdown(fd, SHUT_RDWR); G.peers[dst].fd_tx = -1; r = DSM_E_NODE_DOWN; }   /* lo cierra su hilo lector */ }
    pthread_mutex_unlock(&G.tx_mu[dst]);
    return r;
}

/* ---------- RPC síncrono (solo desde hilos de aplicación) ---------- */
typedef struct { uint32_t txn; sem_t sem; msg_t *reply; } rpc_t;
static rpc_t rpcs[128]; static pthread_mutex_t rpc_mu = PTHREAD_MUTEX_INITIALIZER; static int rpc_init;

int rpc_call(int dst, uint8_t type, uint64_t gpn, uint16_t flags, const void *pl, uint32_t len, msg_t **reply) {
    return rpc_call_ex(dst, type, gpn, flags, pl, len, reply, G.cfg.txn_timeout_ms);
}
int rpc_call_ex(int dst, uint8_t type, uint64_t gpn, uint16_t flags, const void *pl, uint32_t len, msg_t **reply, uint32_t timeout_ms) {
    pthread_mutex_lock(&rpc_mu);
    if (!rpc_init) { for (int i = 0; i < 128; i++) sem_init(&rpcs[i].sem, 0, 0); rpc_init = 1; }
    int slot = -1; for (int i = 0; i < 128; i++) if (!rpcs[i].txn) { slot = i; break; }
    if (slot < 0) { pthread_mutex_unlock(&rpc_mu); return DSM_E_BUSY; }
    uint32_t txn = next_txn(); rpcs[slot].txn = txn; rpcs[slot].reply = NULL;
    pthread_mutex_unlock(&rpc_mu);
    int r = net_send(dst, type, gpn, txn, flags, 0, pl, len);
    if (r == 0 && sem_wait_until(&rpcs[slot].sem, now_ns() + (uint64_t)timeout_ms * 1000000ULL) < 0) { r = DSM_E_TIMEOUT; ST_ADD(timeouts, 1); }
    pthread_mutex_lock(&rpc_mu);
    msg_t *rep = rpcs[slot].reply;
    rpcs[slot].txn = 0; rpcs[slot].reply = NULL;
    while (sem_trywait(&rpcs[slot].sem) == 0) ;           /* una respuesta tardía no debe quedar contada para el próximo uso */
    pthread_mutex_unlock(&rpc_mu);
    if (r == 0 && !rep) r = DSM_E_PROTO;
    if (r == 0) *reply = rep; else msg_free(rep);
    return r;
}
int rpc_deliver(msg_t *m) {
    int ok = 0; pthread_mutex_lock(&rpc_mu);
    for (int i = 0; i < 128; i++) if (rpcs[i].txn == m->h.txn_id) { rpcs[i].reply = m; sem_post(&rpcs[i].sem); ok = 1; break; }
    pthread_mutex_unlock(&rpc_mu); return ok;
}

/* ---------- escucha y lectura ---------- */
typedef struct { int fd; int kind; int out; } conn_t;   /* out: nodo destino si es un canal de salida, -1 si es entrante */

static void *reader_thread(void *arg) {
    conn_t c = *(conn_t *)arg; free(arg);
    int peer = c.out;
    for (;;) {
        msg_t *m = wire_recv(c.fd);
        if (!m) break;
        if (m->h.src >= G.cfg.n_nodes || m->h.src == G.self || m->h.dst != G.self || (peer >= 0 && m->h.src != peer)) {
            LOG(0, "mensaje con origen/destino inválido (src=%u dst=%u): se cierra la conexión", m->h.src, m->h.dst); msg_free(m); break; }
        peer = m->h.src;
        if (c.kind == 1) { member_on_hb(m); msg_free(m); continue; }
        switch (m->h.type) {
        case M_HELLO: case M_HELLO_ACK: member_on_hello(c.fd, m); msg_free(m); break;
        case M_ERROR: LOG(0, "el nodo %d rechazó la conexión: %s", m->h.src, dsm_strerror(m->h.status)); msg_free(m); break;
        case M_GOODBYE: member_on_goodbye(m->h.src); msg_free(m); break;
        default: inbound_push(m); }
    }
    /* este hilo es el único que cierra su socket; antes de cerrarlo se avisa (el número de fd aún no se reutiliza) */
    if (c.out >= 0) member_tx_closed(c.out, c.fd);
    else if (peer >= 0 && c.kind == 0) member_rx_closed(peer, c.fd);
    close(c.fd);
    return NULL;
}

void net_spawn_reader(int fd, int kind, int out) {
    conn_t *c = malloc(sizeof *c); c->fd = fd; c->kind = kind; c->out = out;
    pthread_t t; pthread_create(&t, NULL, reader_thread, c); pthread_detach(t);
}
static int make_listener(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0); int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    inet_pton(AF_INET, G.cfg.bind_addr, &a.sin_addr);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 32)) { LOG(0, "no se puede escuchar en %s:%u: %s", G.cfg.bind_addr, port, strerror(errno)); close(fd); return -1; }
    return fd;
}
static void *accept_thread(void *arg) {
    int kind = (int)(intptr_t)arg; int lfd = kind == 0 ? G.lfd_data : G.lfd_hb;
    while (G.running) {
        struct pollfd p = {lfd, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        int fd = accept(lfd, NULL, NULL); if (fd < 0) continue;
        int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        conn_t *c = malloc(sizeof *c); c->fd = fd; c->kind = kind; c->out = -1;
        pthread_t t; pthread_create(&t, NULL, reader_thread, c); pthread_detach(t);
    }
    return NULL;
}
static pthread_t acc_t[2];
int net_start(void) {
    G.lfd_data = make_listener(cfg_port(&G.cfg, 0, G.self)); G.lfd_hb = make_listener(cfg_port(&G.cfg, 1, G.self));
    if (G.lfd_data < 0 || G.lfd_hb < 0) return DSM_E_IO;
    pthread_create(&acc_t[0], NULL, accept_thread, (void *)0); pthread_create(&acc_t[1], NULL, accept_thread, (void *)1);
    return 0;
}
void net_stop(void) {
    pthread_join(acc_t[0], NULL); pthread_join(acc_t[1], NULL);
    close(G.lfd_data); close(G.lfd_hb);
}

/* conexión saliente con tiempo límite */
int net_connect(uint32_t ip4, uint16_t port, int timeout_ms) {
    int fd = socket(AF_INET, SOCK_STREAM, 0); if (fd < 0) return -1;
    int fl = fcntl(fd, F_GETFL); fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = ip4};
    int r = connect(fd, (struct sockaddr *)&a, sizeof a);
    if (r < 0 && errno == EINPROGRESS) {
        struct pollfd p = {fd, POLLOUT, 0};
        if (poll(&p, 1, timeout_ms) == 1) { int e = 0; socklen_t l = sizeof e; getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l); r = e ? -1 : 0; } else r = -1;
    }
    if (r < 0) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fl); int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    /* un par colgado o desconectado no debe bloquear para siempre al pager ni al heartbeat */
    uint32_t to = 2 * G.cfg.hb_timeout_ms; if (to < 5000) to = 5000;
    struct timeval tv = {to / 1000, (to % 1000) * 1000}; setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return fd;
}
