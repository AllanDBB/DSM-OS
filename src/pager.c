/* pager.c — manejador de SIGSEGV, cola de fallas, hilo pager y protocolo MSI (cliente y hogar) */
#include "internal.h"
#include <sys/mman.h>
#include <ucontext.h>
#include <arpa/inet.h>
#include <endian.h>
#include <sys/syscall.h>

/* ================= ranuras de falla y cola MPSC sin bloqueos ================= */
#define RING 2048
#define MAXSLOTS 1024
static fault_slot_t slots[MAXSLOTS];
static _Atomic int slot_tid[MAXSLOTS];            /* tid del hilo dueño de cada ranura (0 = libre) */
static __thread int my_slot __attribute__((tls_model("initial-exec"))) = -1;
typedef struct { _Atomic size_t seq; fault_req_t req; } cell_t;
static cell_t ring[RING]; static _Atomic size_t enq_pos; static size_t deq_pos;

static bool ring_push(const fault_req_t *r) {
    size_t pos = atomic_load_explicit(&enq_pos, memory_order_relaxed);
    for (;;) {
        cell_t *c = &ring[pos & (RING - 1)]; size_t seq = atomic_load_explicit(&c->seq, memory_order_acquire);
        intptr_t dif = (intptr_t)seq - (intptr_t)pos;
        if (dif == 0) { if (atomic_compare_exchange_weak_explicit(&enq_pos, &pos, pos + 1, memory_order_relaxed, memory_order_relaxed)) {
                c->req = *r; atomic_store_explicit(&c->seq, pos + 1, memory_order_release); return true; } }
        else if (dif < 0) return false;
        else pos = atomic_load_explicit(&enq_pos, memory_order_relaxed);
    }
}
static bool ring_pop(fault_req_t *r) {
    cell_t *c = &ring[deq_pos & (RING - 1)]; size_t seq = atomic_load_explicit(&c->seq, memory_order_acquire);
    if ((intptr_t)seq - (intptr_t)(deq_pos + 1) < 0) return false;
    *r = c->req; atomic_store_explicit(&c->seq, deq_pos + RING, memory_order_release); deq_pos++; return true;
}

/* Seguro desde un manejador de señal: solo usa atómicos, sem_post/sem_wait y clock_gettime. */
/* Reclama una ranura (seguro en señal: atómicos y syscalls). Si no hay libres, recicla la de un hilo que ya terminó. */
static int claim_slot(void) {
    int me = (int)syscall(SYS_gettid), pid = getpid();
    for (int i = 0; i < G.max_threads; i++) { int z = 0; if (atomic_compare_exchange_strong(&slot_tid[i], &z, me)) return i; }
    for (int i = 0; i < G.max_threads; i++) {
        int t = atomic_load(&slot_tid[i]);
        if (t == me || (syscall(SYS_tgkill, pid, t, 0) < 0 && errno == ESRCH)) if (atomic_compare_exchange_strong(&slot_tid[i], &t, me)) return i;
    }
    return -1;
}
int do_fault(uint64_t gpn, int access) {
    int s = my_slot;
    if (s < 0) { s = claim_slot(); if (s < 0) return DSM_E_BUSY; my_slot = s; }
    fault_slot_t *fs = &slots[s]; fs->status = 0; fs->gpn = gpn; fs->access = access;
    uint64_t t0 = now_ns(); fault_req_t r = {.gpn = gpn, .slot = (uint32_t)s, .access = (uint8_t)access};
    while (!ring_push(&r)) ;
    sem_post(&pager_sem);
    while (sem_wait(&fs->wake) < 0 && errno == EINTR) ;
    uint64_t us = (now_ns() - t0) / 1000; ST_ADD(fault_lat_us_avg, us);          /* suma; se divide al reportar */
    uint64_t mx = __atomic_load_n(&G.st.fault_lat_us_max, __ATOMIC_RELAXED);
    while (us > mx && !__atomic_compare_exchange_n(&G.st.fault_lat_us_max, &mx, us, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) ;
    return fs->status;
}

/* ¿La falla fue una escritura? Depende de la arquitectura; solo lee el contexto de la señal (seguro en señal). */
#if defined(__x86_64__)
static int fault_is_write(ucontext_t *uc) { return (uc->uc_mcontext.gregs[REG_ERR] >> 1) & 1; }   /* bit W del código de error */
#elif defined(__aarch64__)
/* El kernel deja un registro esr_context (magic 0x45535201) en __reserved; bit 6 del ESR (WnR) = escritura.
 * Se define la estructura aquí para no mezclar <asm/sigcontext.h> con <signal.h>. */
struct dsm_ctx_hdr { uint32_t magic, size; };
static int fault_is_write(ucontext_t *uc) {
    unsigned char *p = (unsigned char *)uc->uc_mcontext.__reserved, *end = p + sizeof uc->uc_mcontext.__reserved;
    while (p + sizeof(struct dsm_ctx_hdr) <= end) {
        struct dsm_ctx_hdr *h = (struct dsm_ctx_hdr *)p;
        if (h->magic == 0 || h->size < sizeof *h) break;
        if (h->magic == 0x45535201u) { uint64_t esr; memcpy(&esr, p + sizeof *h, sizeof esr); return (int)((esr >> 6) & 1); }
        p += h->size;
    }
    return 1;   /* sin ESR: tratarla como escritura es correcto (una escritura también da permiso de lectura) */
}
#else
#error "Arquitectura no soportada: se requiere x86-64 o aarch64 (ARM64)"
#endif

static void segv_handler(int sig, siginfo_t *si, void *ucv) {
    (void)sig; int saved = errno; uint64_t a = (uint64_t)si->si_addr;
    if (a < G.cfg.gas_base || a >= G.cfg.gas_base + G.gas_bytes) {            /* no es nuestra: comportamiento normal */
        struct sigaction d = {.sa_handler = SIG_DFL}; sigaction(SIGSEGV, &d, NULL); errno = saved; return; }
    int w = fault_is_write((ucontext_t *)ucv);
    uint64_t gpn = (a - G.cfg.gas_base) / G.P; int acc = w ? DSM_WRITE : DSM_READ;
    int st = do_fault(gpn, acc);
    if (st != 0) {
        static const char msg[] = "DSM: acceso a memoria compartida fallido (pagina no asignada o nodo caido); se aborta\n";
        if (write(2, msg, sizeof msg - 1) < 0) { /* sin recurso: se aborta igual */ }
        struct sigaction d = {.sa_handler = SIG_DFL}; sigaction(SIGSEGV, &d, NULL);
    }
    errno = saved;
}
void install_segv(void) {
    for (int i = 0; i < MAXSLOTS; i++) sem_init(&slots[i].wake, 0, 0);
    for (size_t i = 0; i < RING; i++) atomic_init(&ring[i].seq, i);
    struct sigaction sa = {.sa_sigaction = segv_handler, .sa_flags = SA_SIGINFO}; sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
}

/* ================= esperas por página en el nodo solicitante ================= */
typedef struct { uint32_t slot, next; } waiter_t;
static waiter_t wpool[MAXSLOTS + 8]; static uint32_t wfree;
static void waiters_init(void) { for (uint32_t i = 0; i < MAXSLOTS + 8; i++) wpool[i].next = (i + 2 <= MAXSLOTS + 8) ? i + 2 : 0; wfree = 1; }
static void complete_slot(uint32_t slot, int status) { slots[slot].status = status; sem_post(&slots[slot].wake); }
static void add_waiter(uint64_t gpn, uint32_t slot) {
    if (!wfree) { complete_slot(slot, DSM_E_BUSY); return; }
    uint32_t n = wfree - 1; wfree = wpool[n].next; wpool[n].slot = slot; wpool[n].next = G.wait_head[gpn]; G.wait_head[gpn] = n + 1;
}
static void wake_waiters(uint64_t gpn, int status) {
    uint32_t n = G.wait_head[gpn]; G.wait_head[gpn] = 0;
    if (G.pend[gpn]) { G.pend[gpn] = 0; G.npend--; }
    while (n) { uint32_t i = n - 1, nx = wpool[i].next; complete_slot(wpool[i].slot, status); wpool[i].next = wfree; wfree = n; n = nx; }
}

/* ================= retención mínima (anti-inanición) ================= */
static struct { uint64_t gpn, until; } hold[256];
static void set_hold(uint64_t gpn) { hold[gpn & 255].gpn = gpn; hold[gpn & 255].until = now_ns() + (uint64_t)G.cfg.min_hold_us * 1000; }
static uint64_t hold_until(uint64_t gpn) { return hold[gpn & 255].gpn == gpn && hold[gpn & 255].until > now_ns() ? hold[gpn & 255].until : 0; }

/* ================= operaciones locales sobre una página ================= */
static inline uint8_t *app_pg(uint64_t g) { return G.app + g * G.P; }
static inline uint8_t *sys_pg(uint64_t g) { return G.sys + g * G.P; }

static void install(uint64_t gpn, int granted, const uint8_t *data) {      /* copiar primero, subir permisos después */
    if (data) memcpy(sys_pg(gpn), data, G.P);
    mprotect(app_pg(gpn), G.P, granted == PS_M ? PROT_READ | PROT_WRITE : PROT_READ);
    G.pt[gpn].state = granted; G.pt[gpn].version++;
    if (G.wait_head[gpn]) set_hold(gpn);
    wake_waiters(gpn, 0);
}
static void local_invalidate(uint64_t gpn) {
    switch (G.pt[gpn].state) {
    case PS_S: mprotect(app_pg(gpn), G.P, PROT_NONE); G.pt[gpn].state = PS_I; break;
    case PS_SM_P: mprotect(app_pg(gpn), G.P, PROT_NONE); G.pt[gpn].state = PS_IM_P; break;
    default: break; }
}
bool node_alive(int n) { return n == G.self || (n >= 0 && n < DSM_MAX_NODES && G.peers[n].state != ND_DOWN && G.peers[n].state != ND_OFFLINE); }
static void local_discard(uint64_t gpn) {
    switch (G.pt[gpn].state) {
    case PS_S: case PS_M: mprotect(app_pg(gpn), G.P, PROT_NONE); G.pt[gpn].state = PS_I; break;
    case PS_SM_P: mprotect(app_pg(gpn), G.P, PROT_NONE); G.pt[gpn].state = PS_IM_P; break;
    default: break; }
}
static void fail_waiters(uint64_t gpn, int err) {
    local_pte_t *p = &G.pt[gpn];
    if (p->state == PS_IS_P || p->state == PS_IM_P) p->state = PS_I; else if (p->state == PS_SM_P) p->state = PS_S;
    wake_waiters(gpn, err);
}

/* ================= falla de un hilo de aplicación ================= */
static void handle_fault(const fault_req_t *r) {
    uint64_t gpn = r->gpn; uint32_t slot = r->slot; int access = r->access;
    if (gpn >= G.total_pages) { complete_slot(slot, DSM_E_INVAL); return; }
    uint32_t home = gpn / G.S;
    if (home >= G.cfg.n_nodes) { complete_slot(slot, DSM_E_NOT_ALLOC); return; }
    if ((int)home != G.self) { int s = G.peers[home].state; if (s == ND_DOWN || s == ND_OFFLINE) { complete_slot(slot, DSM_E_NODE_DOWN); return; } }
    local_pte_t *p = &G.pt[gpn]; uint16_t flags = 0;
    switch (p->state) {
    case PS_M: complete_slot(slot, 0); return;
    case PS_S: if (access == DSM_READ) { complete_slot(slot, 0); return; }
               p->state = PS_SM_P; flags = F_WRITE | F_HAVE_COPY; ST_ADD(upgrade_faults, 1); break;
    case PS_I: if (access == DSM_WRITE) { p->state = PS_IM_P; flags = F_WRITE; ST_ADD(write_faults, 1); }
               else { p->state = PS_IS_P; ST_ADD(read_faults, 1); } break;
    default: add_waiter(gpn, slot); return; }
    if (!G.pend[gpn]) { G.pend[gpn] = (uint32_t)(now_ms() - G.start_ms) + 1; G.npend++; }
    add_waiter(gpn, slot);
    if (net_send(home, M_PAGE_REQUEST, gpn, next_txn(), flags, 0, NULL, 0) != 0) fail_waiters(gpn, DSM_E_NODE_DOWN);
}

/* ================= hogar: directorio y transacciones ================= */
typedef struct { uint32_t next; uint32_t txn; uint8_t node, access; } pq_t;
static pq_t pq[4096]; static uint32_t pq_free;
static void pq_init(void) { for (uint32_t i = 0; i < 4096; i++) pq[i].next = i + 2 <= 4096 ? i + 2 : 0; pq_free = 1; }
static inline bool mine(uint64_t gpn) { return gpn < G.total_pages && gpn / G.S == (uint64_t)G.self; }
static inline dir_entry_t *dir_of(uint64_t gpn) { return &G.dir[gpn - (uint64_t)G.self * G.S]; }

static void send_nack(int R, uint64_t gpn, uint32_t txn, int err) { net_send(R, M_PAGE_NACK, gpn, txn, 0, err, NULL, 0); }

static void reply_data(uint64_t gpn, dir_entry_t *d, int granted) {
    int R = d->cur_node;
    if (R == G.self) { install(gpn, granted, NULL); return; }               /* el marco del hogar ya es válido */
    size_t n = sizeof(page_data_t) + G.P; uint8_t *buf = malloc(n);
    page_data_t pd = {.version = htonl(d->version), .granted = granted, .page_size = htonl(G.P), .copyset = htonl(d->copyset)};
    memcpy(buf, &pd, sizeof pd); memcpy(buf + sizeof pd, sys_pg(gpn), G.P);
    if (net_send(R, M_PAGE_DATA, gpn, d->cur_txn, 0, 0, buf, n) == 0) ST_ADD(pages_sent, 1);
    free(buf);
}
static void grant_write(uint64_t gpn, dir_entry_t *d) {
    int R = d->cur_node; bool had = (d->copyset >> R) & 1, have = d->cur_access & 4;
    if (!node_alive(R)) {                                   /* el solicitante cayó: el hogar queda como dueño (su copia es la vigente) */
        d->version++; d->dstate = DIR_MODIFIED; d->owner = G.self; d->copyset = 1u << G.self;
        mprotect(app_pg(gpn), G.P, PROT_READ | PROT_WRITE); G.pt[gpn].state = PS_M; G.pt[gpn].version++; return; }
    d->version++; d->dstate = DIR_MODIFIED; d->owner = R; d->copyset = 1u << R;
    if (R == G.self) install(gpn, PS_M, NULL);
    else if (had && have) { uint32_t v = htonl(d->version); net_send(R, M_PAGE_GRANT, gpn, d->cur_txn, 0, 0, &v, 4); }
    else reply_data(gpn, d, PS_M);
}

/* 1 = transacción terminada de inmediato; 0 = espera mensajes (ACK o FETCH_DATA) */
static int home_start(uint64_t gpn, dir_entry_t *d) {
    int R = d->cur_node, H = G.self; bool write = d->cur_access & 2;
    if (d->dstate == DIR_FREE || d->dstate == DIR_RESERVED) { send_nack(R, gpn, d->cur_txn, DSM_E_NOT_ALLOC); return 1; }
    if (d->dstate == DIR_LOST) { send_nack(R, gpn, d->cur_txn, DSM_E_LOST); return 1; }
    if (write) {
        if (d->dstate == DIR_SHARED) {
            uint32_t t = d->copyset & ~(1u << R); uint32_t mask = 0;
            for (int n = 0; n < DSM_MAX_NODES; n++) if ((t >> n) & 1) {
                if (n == H) local_invalidate(gpn);
                else if (node_alive(n) && net_send(n, M_INVALIDATE, gpn, d->cur_txn, 0, 0, NULL, 0) == 0) { mask |= 1u << n; ST_ADD(invalidates_sent, 1); }
            }
            if (!mask) { grant_write(gpn, d); return 1; }
            d->ack_mask = mask; return 0;
        }
        if (d->owner == R) { grant_write(gpn, d); return 1; }
        if (d->owner == H) {
            mprotect(app_pg(gpn), G.P, PROT_NONE); G.pt[gpn].state = PS_I; grant_write(gpn, d); return 1; }
        if (net_send(d->owner, M_FETCH, gpn, d->cur_txn, F_INVALIDATE, 0, NULL, 0) != 0) { send_nack(R, gpn, d->cur_txn, DSM_E_LOST); return 1; }
        ST_ADD(fetches_sent, 1); return 0;
    }
    if (d->dstate == DIR_SHARED) { d->copyset |= 1u << R; reply_data(gpn, d, PS_S); return 1; }
    if (d->owner == R) { reply_data(gpn, d, PS_M); return 1; }
    if (d->owner == H) {
        mprotect(app_pg(gpn), G.P, PROT_READ); G.pt[gpn].state = PS_S;
        d->copyset = (1u << H) | (1u << R); d->dstate = DIR_SHARED; d->version++;
        reply_data(gpn, d, PS_S); return 1;
    }
    if (net_send(d->owner, M_FETCH, gpn, d->cur_txn, F_DOWNGRADE, 0, NULL, 0) != 0) { send_nack(R, gpn, d->cur_txn, DSM_E_LOST); return 1; }
    ST_ADD(fetches_sent, 1); return 0;
}
static void home_next(uint64_t gpn, dir_entry_t *d) {
    for (;;) {
        d->busy = 0; d->ack_mask = 0;
        if (!d->wait_head) return;
        uint32_t i = d->wait_head - 1; d->wait_head = pq[i].next;
        d->cur_node = pq[i].node; d->cur_access = pq[i].access; d->cur_txn = pq[i].txn; pq[i].next = pq_free; pq_free = i + 1;
        if (!node_alive(d->cur_node)) continue;             /* solicitante caído: se descarta */
        d->busy = 1; if (!home_start(gpn, d)) return;
    }
}
static void home_request(int R, uint64_t gpn, uint32_t txn, uint8_t access) {
    if (gpn / G.S != (uint32_t)G.self) { LOG(0, "PAGE_REQUEST de página ajena gpn=%lu", (unsigned long)gpn); send_nack(R, gpn, txn, DSM_E_INVAL); return; }
    if (!node_alive(R)) return;
    dir_entry_t *d = dir_of(gpn);
    if (d->busy) {
        if (!pq_free) { send_nack(R, gpn, txn, DSM_E_BUSY); return; }
        uint32_t i = pq_free - 1; pq_free = pq[i].next; pq[i].node = R; pq[i].access = access; pq[i].txn = txn; pq[i].next = 0;
        if (!d->wait_head) d->wait_head = i + 1; else { uint32_t j = d->wait_head - 1; while (pq[j].next) j = pq[j].next - 1; pq[j].next = i + 1; }
        return;
    }
    d->busy = 1; d->cur_node = R; d->cur_access = access; d->cur_txn = txn;
    if (home_start(gpn, d)) home_next(gpn, d);
}

static void fetch_complete(uint64_t gpn, dir_entry_t *d) {      /* los datos del dueño ya están en la vista de sistema */
    if (d->cur_access & 2) grant_write(gpn, d);
    else { int O = d->owner, R = d->cur_node; d->copyset = (1u << O) | (node_alive(R) ? 1u << R : 0); d->dstate = DIR_SHARED; d->version++; reply_data(gpn, d, PS_S); }
}

/* ================= caída o salida de un nodo ================= */
static void node_down(int n) {
    LOG(1, "limpieza de estado por la caída/salida del nodo %d", n);
    for (uint32_t i = 0; i < G.S; i++) {
        dir_entry_t *d = &G.dir[i]; uint64_t gpn = (uint64_t)G.self * G.S + i;
        if (d->dstate == DIR_FREE || d->dstate == DIR_RESERVED) continue;
        d->copyset &= ~(1u << n);
        if (d->busy) {
            if (d->ack_mask & (1u << n)) { d->ack_mask &= ~(1u << n); if (!d->ack_mask) { grant_write(gpn, d); home_next(gpn, d); } }
            else if (d->dstate == DIR_MODIFIED && d->owner == n && !d->ack_mask && d->cur_node != n) {
                d->dstate = DIR_LOST; d->copyset = 0; send_nack(d->cur_node, gpn, d->cur_txn, DSM_E_LOST); home_next(gpn, d); }
            continue;
        }
        if (d->dstate == DIR_MODIFIED && d->owner == n) { d->dstate = DIR_LOST; d->copyset = 0; LOG(1, "página %lu perdida (modificada en el nodo %d)", (unsigned long)gpn, n); }
        else if (d->dstate == DIR_SHARED && d->copyset == 0) {         /* quedó solo la copia del hogar */
            d->dstate = DIR_MODIFIED; d->owner = G.self; d->copyset = 1u << G.self;
            mprotect(app_pg(gpn), G.P, PROT_READ | PROT_WRITE); G.pt[gpn].state = PS_M; }
    }
    uint64_t lo = (uint64_t)n * G.S, hi = lo + G.S; if (hi > G.total_pages) hi = G.total_pages;
    for (uint64_t g = lo; g < hi; g++) if (G.wait_head[g]) fail_waiters(g, DSM_E_NODE_DOWN);
    sync_node_down(n);
}

/* ================= vencimiento de fallas pendientes ================= */
static void sweep_timeouts(void) {
    static uint64_t last; uint64_t t = now_ns();
    if (!G.npend || t - last < 250000000ULL) return;
    last = t; uint32_t now = (uint32_t)(now_ms() - G.start_ms) + 1;
    for (uint64_t g = 0; g < G.total_pages && G.npend; g++)
        if (G.pend[g] && now - G.pend[g] > G.cfg.txn_timeout_ms) { LOG(1, "falla de la página %lu vencida (%u ms)", (unsigned long)g, now - G.pend[g]); ST_ADD(timeouts, 1); fail_waiters(g, DSM_E_TIMEOUT); }
}

/* ================= devolución de páginas al terminar ================= */
static sem_t wb_sem;
void pager_flush(void) {
    int sent = 0;
    pthread_mutex_lock(&G.big);
    for (uint64_t g = 0; g < G.total_pages; g++) {
        uint32_t home = g / G.S;
        if ((int)home == G.self || G.pt[g].state != PS_M || !node_alive(home)) continue;
        size_t n = sizeof(page_data_t) + G.P; uint8_t *buf = malloc(n);
        page_data_t pd = {.version = htonl(G.pt[g].version), .granted = 0, .page_size = htonl(G.P)};
        memcpy(buf, &pd, sizeof pd); memcpy(buf + sizeof pd, sys_pg(g), G.P);
        if (net_send(home, M_PAGE_WRITEBACK, g, next_txn(), 0, 0, buf, n) == 0) { sent++; ST_ADD(writebacks, 1); mprotect(app_pg(g), G.P, PROT_NONE); G.pt[g].state = PS_I; }
        free(buf);
    }
    pthread_mutex_unlock(&G.big);
    uint64_t end = now_ns() + 5000000000ULL + (uint64_t)sent * 2000000ULL;   /* 5 s + 2 ms por página */
    for (int i = 0; i < sent; i++) if (sem_wait_until(&wb_sem, end) < 0) { LOG(1, "writeback: %d de %d páginas sin confirmar", sent - i, sent); break; }
    if (sent) LOG(1, "devueltas %d páginas modificadas a sus hogares", sent);
}

/* ================= manejo de mensajes ================= */
static void handle_inner(msg_t *m) {
    uint64_t gpn = m->h.gpn; int src = m->h.src;
    switch (m->h.type) {
    case M_PAGE_REQUEST:
        if (gpn >= G.total_pages) { send_nack(src, gpn, m->h.txn_id, DSM_E_INVAL); break; }
        home_request(src, gpn, m->h.txn_id, ((m->h.flags & F_WRITE) ? 2 : 1) | ((m->h.flags & F_HAVE_COPY) ? 4 : 0)); break;
    case M_PAGE_DATA: {
        if (gpn >= G.total_pages || m->h.length < sizeof(page_data_t)) { LOG(0, "PAGE_DATA inválido"); break; }
        page_data_t pd; memcpy(&pd, m->pl, sizeof pd);
        if (pd.granted != PS_S && pd.granted != PS_M) { LOG(0, "PAGE_DATA con 'granted' inválido"); break; }
        if (m->h.length != sizeof pd + G.P) { LOG(0, "PAGE_DATA con tamaño %u inesperado", m->h.length); break; }
        ST_ADD(pages_recv, 1); install(gpn, pd.granted, m->pl + sizeof pd); break; }
    case M_PAGE_GRANT:
        if (gpn >= G.total_pages) break;
        if (G.pt[gpn].state == PS_SM_P || G.pt[gpn].state == PS_S) install(gpn, PS_M, NULL);   /* S: la falla venció pero el hogar ya nos hizo dueños */ else LOG(1, "PAGE_GRANT inesperado gpn=%lu estado=%d", (unsigned long)gpn, G.pt[gpn].state);
        break;
    case M_PAGE_NACK:
        if (gpn < G.total_pages && gpn / G.S == (uint32_t)G.self && src != G.self) {      /* el dueño no pudo entregar la página del hogar */
            dir_entry_t *d = dir_of(gpn);
            if (d->busy && d->cur_txn == m->h.txn_id && d->owner == src && !d->ack_mask && d->cur_node != src) {
                LOG(1, "el nodo %d no entregó la página %lu: se marca perdida", src, (unsigned long)gpn);
                d->dstate = DIR_LOST; d->copyset = 0; send_nack(d->cur_node, gpn, d->cur_txn, DSM_E_LOST); home_next(gpn, d); }
            break; }
        if (gpn < G.total_pages) fail_waiters(gpn, m->h.status);
        break;
    case M_INVALIDATE:
        if (gpn >= G.total_pages) break;
        ST_ADD(invalidates_recv, 1);
        if (m->h.flags & F_DISCARD) local_discard(gpn); else local_invalidate(gpn);
        if (m->h.txn_id) net_send(src, M_INVALIDATE_ACK, gpn, m->h.txn_id, 0, 0, NULL, 0);
        break;
    case M_INVALIDATE_ACK: {
        if (!m->h.txn_id || !mine(gpn)) break;
        dir_entry_t *d = dir_of(gpn);
        if (!d->busy || d->cur_txn != m->h.txn_id || !(d->ack_mask & (1u << src))) { LOG(1, "ACK obsoleto gpn=%lu", (unsigned long)gpn); break; }
        d->ack_mask &= ~(1u << src);
        if (!d->ack_mask) { grant_write(gpn, d); home_next(gpn, d); }
        break; }
    case M_PAGE_WRITEBACK: {
        if (gpn >= G.total_pages || gpn / G.S != (uint32_t)G.self || m->h.length != sizeof(page_data_t) + G.P) { LOG(0, "PAGE_WRITEBACK inválido"); break; }
        dir_entry_t *d = dir_of(gpn); ST_ADD(pages_recv, 1);
        if (d->dstate == DIR_MODIFIED && d->owner == src) {
            memcpy(sys_pg(gpn), m->pl + sizeof(page_data_t), G.P);
            if (d->busy && !d->ack_mask && d->cur_node != src) { fetch_complete(gpn, d); home_next(gpn, d); }   /* contesta el FETCH pendiente */
            else if (!d->busy) {                                  /* el hogar recupera la página */
                d->dstate = DIR_MODIFIED; d->owner = G.self; d->copyset = 1u << G.self; d->version++;
                mprotect(app_pg(gpn), G.P, PROT_READ | PROT_WRITE); G.pt[gpn].state = PS_M; G.pt[gpn].version++; }
        }
        net_send(src, M_WRITEBACK_ACK, gpn, m->h.txn_id, 0, 0, NULL, 0); break; }
    case M_WRITEBACK_ACK: sem_post(&wb_sem); break;
    case M_NODE_DOWN: node_down(src); if (m->h.status) alloc_drop_owner(src, (int32_t)(uint32_t)m->h.gpn); break;
    case M_LOCK_ACQUIRE: case M_LOCK_RELEASE: case M_BARRIER_ARRIVE: sync_handle_msg(m); break;
    case M_LOCK_GRANT: if (!rpc_deliver(m)) { sync_late_grant(m); break; } return;
    case M_BARRIER_RELEASE: if (!rpc_deliver(m)) break; return;
    case M_FETCH: {
        if (gpn >= G.total_pages) break;
        ST_ADD(fetches_recv, 1);
        if (G.pt[gpn].state != PS_M) { net_send(src, M_PAGE_NACK, gpn, m->h.txn_id, 0, DSM_E_NOT_OWNER, NULL, 0); break; }
        if (m->h.flags & F_DOWNGRADE) { mprotect(app_pg(gpn), G.P, PROT_READ); G.pt[gpn].state = PS_S; }
        else { mprotect(app_pg(gpn), G.P, PROT_NONE); G.pt[gpn].state = PS_I; }
        size_t n = sizeof(page_data_t) + G.P; uint8_t *buf = malloc(n);
        page_data_t pd = {.version = htonl(G.pt[gpn].version), .granted = 0, .page_size = htonl(G.P)};
        memcpy(buf, &pd, sizeof pd); memcpy(buf + sizeof pd, sys_pg(gpn), G.P);
        if (net_send(src, M_FETCH_DATA, gpn, m->h.txn_id, 0, 0, buf, n) == 0) ST_ADD(pages_sent, 1);
        free(buf); break; }
    case M_FETCH_DATA: {
        if (!mine(gpn)) break;
        dir_entry_t *d = dir_of(gpn);
        if (!d->busy || d->cur_txn != m->h.txn_id || m->h.length != sizeof(page_data_t) + G.P) { LOG(1, "FETCH_DATA obsoleto gpn=%lu", (unsigned long)gpn); break; }
        memcpy(sys_pg(gpn), m->pl + sizeof(page_data_t), G.P); ST_ADD(pages_recv, 1);
        fetch_complete(gpn, d); home_next(gpn, d); break; }
    case M_ALLOC_RESERVE: case M_ALLOC_COMMIT: case M_ALLOC_ABORT: case M_ALLOC_QUERY: case M_ALLOC_FREE: case M_ALLOC_FIND: alloc_handle_msg(m); break;
    case M_ALLOC_REPLY: if (!rpc_deliver(m)) LOG(1, "ALLOC_REPLY sin solicitud pendiente"); else return;   /* rpc_deliver conserva m */
        break;
    default: LOG(1, "mensaje 0x%02x de nodo %d ignorado", m->h.type, src); }
    msg_free(m);
}

/* ================= diferimiento por retención mínima ================= */
static msg_t *def_head, *def_tail;
static bool is_page_msg(int t) { return t == M_INVALIDATE || t == M_FETCH || t == M_PAGE_DATA || t == M_PAGE_GRANT || t == M_PAGE_REQUEST; }
static bool needs_hold(msg_t *m) {
    switch (m->h.type) {
    case M_INVALIDATE: case M_FETCH: return hold_until(m->h.gpn) != 0;
    case M_PAGE_REQUEST: return hold_until(m->h.gpn) != 0 && (G.pt[m->h.gpn].state == PS_S || G.pt[m->h.gpn].state == PS_M);
    default: return false; }
}
static bool gpn_deferred(uint64_t gpn) { for (msg_t *p = def_head; p; p = p->next) if (p->h.gpn == gpn && is_page_msg(p->h.type)) return true; return false; }
static void defer(msg_t *m) { m->next = NULL; if (def_tail) def_tail->next = m; else def_head = m; def_tail = m; }

void coh_handle(msg_t *m) {
    if (is_page_msg(m->h.type) && m->h.gpn < G.total_pages && (gpn_deferred(m->h.gpn) || needs_hold(m))) { defer(m); return; }
    handle_inner(m);
}
void coh_try_deferred(void) {
    msg_t *prev = NULL, *m = def_head; uint64_t blocked[64]; int nb = 0;
    while (m) {
        msg_t *nx = m->next; bool known = false;
        for (int i = 0; i < nb; i++) if (blocked[i] == m->h.gpn) known = true;
        if (known || needs_hold(m)) {                     /* conserva el orden por página */
            if (!known) { if (nb == 64) break; blocked[nb++] = m->h.gpn; }
            prev = m; m = nx; continue; }
        if (prev) prev->next = nx; else def_head = nx; if (def_tail == m) def_tail = prev;
        handle_inner(m); m = nx;      /* handle_inner libera m */
    }
}
int64_t coh_next_due_ns(void) {
    uint64_t best = 0, now = now_ns();
    for (msg_t *m = def_head; m; m = m->next) { uint64_t u = hold_until(m->h.gpn); if (u && (!best || u < best)) best = u; }
    if (!def_head) return -1;
    if (!best) return 0;
    return best > now ? (int64_t)(best - now) : 0;
}

/* ================= hilo pager ================= */
static pthread_t pager_t;
static void *pager_main(void *arg) {
    (void)arg;
    while (G.running) {
        int64_t due = coh_next_due_ns();
        int64_t wait_ns = due < 0 || due > 200000000LL ? 200000000LL : due + 20000;      /* hasta el próximo vencimiento */
        if (sem_wait_until(&pager_sem, now_ns() + (uint64_t)wait_ns) < 0 && errno == ETIMEDOUT && G.verbose >= 2) {
            pthread_mutex_lock(&G.big); LOG(2, "pager: despertó por tiempo (def=%p, due=%ld ms, in=%d)", (void *)def_head, (long)(due / 1000000), inbound_pop_peek()); pthread_mutex_unlock(&G.big); }
        pthread_mutex_lock(&G.big);
        fault_req_t r; msg_t *m;
        for (;;) {
            bool any = false;
            while (ring_pop(&r)) { handle_fault(&r); any = true; }
            while ((m = inbound_pop())) { coh_handle(m); any = true; }
            if (!any) break;
        }
        coh_try_deferred(); sweep_timeouts();
        pthread_mutex_unlock(&G.big);
    }
    return NULL;
}
int pager_start(void) { sem_init(&pager_sem, 0, 0); sem_init(&wb_sem, 0, 0); waiters_init(); pq_init(); pthread_mutex_init(&G.big, NULL); return pthread_create(&pager_t, NULL, pager_main, NULL); }
void pager_stop(void) { sem_post(&pager_sem); pthread_join(pager_t, NULL); }
