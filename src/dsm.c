/* dsm.c — ciclo de vida, asignación, lectura/escritura y consulta de estado */
#define _GNU_SOURCE
#include "internal.h"
#include <sys/mman.h>
#include <arpa/inet.h>
#include <endian.h>
#include <ifaddrs.h>
#include <netinet/in.h>

static uint32_t alloc_seq;
static uint32_t new_alloc_id(void) { return ((uint32_t)G.self << 24) | (__atomic_add_fetch(&alloc_seq, 1, __ATOMIC_RELAXED) & 0xFFFFFF); }
static uint8_t *sys_of(uint64_t g) { return G.sys + g * G.P; }

/* ---------- asignación en el segmento propio (todas con G.big tomado) ---------- */
static int find_run(uint32_t n, uint32_t *off) {
    uint32_t run = 0;
    for (uint32_t i = 0; i < G.S; i++) {
        if (G.dir[i].dstate == DIR_FREE) { if (++run == n) { *off = i + 1 - n; return 0; } } else run = 0;
    }
    return DSM_E_NO_RUN;
}
static int reserve_locked(uint32_t n, uint64_t *gpn) {
    if (G.free_pages < n) return DSM_E_NO_MEM;
    uint32_t off; if (find_run(n, &off)) return DSM_E_NO_RUN;
    for (uint32_t i = 0; i < n; i++) G.dir[off + i].dstate = DIR_RESERVED;
    G.free_pages -= n; *gpn = (uint64_t)G.self * G.S + off; return 0;
}
static int reserve_exact_locked(uint64_t gpn, uint32_t n) {            /* tramo exacto (asignaciones que cruzan segmentos) */
    if (n == 0 || gpn / G.S != (uint32_t)G.self || (gpn % G.S) + n > G.S) return DSM_E_INVAL;
    uint64_t off = gpn % G.S;
    for (uint32_t i = 0; i < n; i++) if (G.dir[off + i].dstate != DIR_FREE) return DSM_E_NO_RUN;
    for (uint32_t i = 0; i < n; i++) G.dir[off + i].dstate = DIR_RESERVED;
    G.free_pages -= n; return 0;
}
static int commit_locked(uint64_t gpn, const alloc_reserve_t *a) {
    uint32_t n = a->npages;
    if (n == 0 || gpn / G.S != (uint32_t)G.self || (gpn % G.S) + n > G.S) return DSM_E_INVAL;
    uint64_t off = gpn % G.S;
    for (uint32_t i = 0; i < n; i++) if (G.dir[off + i].dstate != DIR_RESERVED) return DSM_E_NOT_ALLOC;
    alloc_entry_t *e = NULL; for (uint32_t i = 0; i < G.cfg.max_allocs; i++) if (!G.allocs[i].npages) { e = &G.allocs[i]; break; }
    if (!e) return DSM_E_NO_MEM;                                             /* tabla de asignaciones llena */
    memset(e, 0, sizeof *e); e->alloc_id = a->alloc_id; e->owner_pid = a->owner_pid; e->start_gpn = gpn; e->npages = n;
    e->total_pages = a->total_pages; e->first_seq = a->first_seq; e->owner_node = a->owner_node; e->create_ms = now_ms();
    memcpy(e->tag, a->tag, DSM_TAG_LEN - 1);
    for (uint32_t i = 0; i < n; i++) {
        dir_entry_t *d = &G.dir[off + i]; d->dstate = DIR_MODIFIED; d->owner = G.self; d->copyset = 1u << G.self;
        d->version = 1; d->alloc_id = a->alloc_id; d->seq = a->first_seq + i; G.pt[gpn + i].state = PS_M; G.pt[gpn + i].version = 1;
    }
    mprotect(G.app + gpn * G.P, (size_t)n * G.P, PROT_READ | PROT_WRITE);   /* páginas nuevas: en cero, M local */
    return 0;
}
static void abort_locked(uint64_t gpn, uint32_t n) {
    uint64_t off = gpn % G.S;
    for (uint32_t i = 0; i < n && off + i < G.S; i++) if (G.dir[off + i].dstate == DIR_RESERVED) { G.dir[off + i].dstate = DIR_FREE; G.free_pages++; }
}
/* libera un tramo: invalida (descarta) toda copia remota y deja las páginas en cero */
static int free_extent_locked(uint64_t gpn, uint32_t expect_seq, alloc_info_t *info) {
    alloc_entry_t *e = NULL;
    for (uint32_t i = 0; i < G.cfg.max_allocs; i++) if (G.allocs[i].npages && G.allocs[i].start_gpn == gpn) { e = &G.allocs[i]; break; }
    if (!e || e->first_seq != expect_seq) return DSM_E_NOT_ALLOC;
    uint64_t off = gpn % G.S; uint32_t n = e->npages;
    for (uint32_t k = 0; k < n; k++) if (G.dir[off + k].busy || G.dir[off + k].wait_head) return DSM_E_BUSY;
    for (uint32_t k = 0; k < n; k++) {
        dir_entry_t *d = &G.dir[off + k]; uint64_t g = gpn + k;
        uint32_t t = d->copyset; if (d->dstate == DIR_MODIFIED) t |= 1u << d->owner;
        for (int x = 0; x < DSM_MAX_NODES; x++) if (((t >> x) & 1) && x != G.self && node_alive(x)) net_send(x, M_INVALIDATE, g, 0, F_DISCARD, 0, NULL, 0);
        if (G.pt[g].state != PS_I) { mprotect(G.app + g * G.P, G.P, PROT_NONE); G.pt[g].state = PS_I; }
        memset(sys_of(g), 0, G.P); memset(d, 0, sizeof *d);
    }
    G.free_pages += n;
    if (info) { info->alloc_id = e->alloc_id; info->total_pages = e->total_pages; info->ext_pages = n; info->first_seq = e->first_seq; }
    memset(e, 0, sizeof *e); return 0;
}
/* el proceso creador cayó sin despedirse: sus asignaciones alojadas aquí se liberan (si terminó con GOODBYE, quedan
 * hasta un dsm_free explícito: así un archivo guardado sobrevive al programa que lo guardó) */
void alloc_drop_owner(int node, int32_t pid) {            /* solo lo que creó ESE proceso (no lo guardado por otros) */
    uint32_t n = 0, pages = 0;
    for (uint32_t i = 0; i < G.cfg.max_allocs; i++) {
        alloc_entry_t *e = &G.allocs[i];
        if (e->npages && e->owner_node == node && e->owner_pid == pid) { uint32_t np = e->npages; if (!free_extent_locked(e->start_gpn, e->first_seq, NULL)) { n++; pages += np; } }
    }
    if (n) LOG(1, "liberados %u tramos (%u páginas) del proceso %d del nodo %d, que cayó sin despedirse", n, pages, pid, node);
}
int dsm_home_of(const void *p) {
    if (!G.inited) return -1;
    uint64_t a = (uint64_t)(uintptr_t)p;
    if (a < G.cfg.gas_base || a >= G.cfg.gas_base + G.gas_bytes) return -1;
    return (int)(((a - G.cfg.gas_base) / G.P) / G.S);
}
static int find_local(const char *tag, alloc_info_t *info, uint64_t *gpn) {
    for (uint32_t i = 0; i < G.cfg.max_allocs; i++) {
        alloc_entry_t *e = &G.allocs[i];
        if (e->npages && e->first_seq == 0 && !strncmp(e->tag, tag, DSM_TAG_LEN - 1)) {
            *gpn = e->start_gpn; info->alloc_id = e->alloc_id; info->total_pages = e->total_pages; info->ext_pages = e->npages; info->first_seq = 0; return 0; }
    }
    return DSM_E_NOT_ALLOC;
}
static void run_info(alloc_reply_t *q) {                                  /* huecos libres del segmento: cabeza, cola y tramo mayor */
    uint32_t head = 0, tail = 0, best = 0, run = 0;
    while (head < G.S && G.dir[head].dstate == DIR_FREE) head++;
    while (tail < G.S && G.dir[G.S - 1 - tail].dstate == DIR_FREE) tail++;
    for (uint32_t i = 0; i < G.S; i++) { if (G.dir[i].dstate == DIR_FREE) { if (++run > best) best = run; } else run = 0; }
    q->largest_free_run = best; q->free_pages = G.free_pages; q->free_head = head; q->free_tail = tail;
}

static void ar_swap(alloc_reserve_t *a) {
    a->alloc_id = htobe32(a->alloc_id); a->owner_pid = htobe32(a->owner_pid); a->start_gpn = htobe64(a->start_gpn);
    a->npages = htobe32(a->npages); a->first_seq = htobe32(a->first_seq); a->total_pages = htobe32(a->total_pages);
}
static void info_swap(alloc_info_t *i) { i->alloc_id = ntohl(i->alloc_id); i->total_pages = ntohl(i->total_pages); i->ext_pages = ntohl(i->ext_pages); i->first_seq = ntohl(i->first_seq); }
static void rep_swap(alloc_reply_t *r) { r->largest_free_run = ntohl(r->largest_free_run); r->free_pages = ntohl(r->free_pages); r->free_head = ntohl(r->free_head); r->free_tail = ntohl(r->free_tail); }

/* núcleo común (G.big tomado): lo usan el hilo pager (mensajes) y los hilos locales (operaciones propias) */
static int alloc_exec(uint8_t type, uint16_t flags, alloc_reserve_t *a, uint64_t *gpn, alloc_info_t *info, alloc_reply_t *q) {
    switch (type) {
    case M_ALLOC_RESERVE:
        if (a->npages == 0 || a->npages > G.S) return DSM_E_INVAL;
        if (flags & F_EXACT) { *gpn = a->start_gpn; return reserve_exact_locked(a->start_gpn, a->npages); }
        return reserve_locked(a->npages, gpn);
    case M_ALLOC_COMMIT: return commit_locked(a->start_gpn, a);
    case M_ALLOC_ABORT: abort_locked(a->start_gpn, a->npages); return 0;
    case M_ALLOC_QUERY: run_info(q); return 0;
    case M_ALLOC_FREE: return free_extent_locked(a->start_gpn, a->first_seq, info);
    case M_ALLOC_FIND: return find_local(a->tag, info, gpn);
    default: return DSM_E_PROTO; }
}

/* mensajes ALLOC_* recibidos por el pager (G.big ya tomado) */
int alloc_handle_msg(msg_t *m) {
    alloc_reserve_t a; uint64_t gpn = m->h.gpn; alloc_info_t info = {0}; alloc_reply_t q = {0};
    if (m->h.length != sizeof a) { net_send(m->h.src, M_ALLOC_REPLY, 0, m->h.txn_id, 0, DSM_E_PROTO, NULL, 0); return -1; }
    memcpy(&a, m->pl, sizeof a); a.alloc_id = ntohl(a.alloc_id); a.owner_pid = ntohl(a.owner_pid); a.start_gpn = be64toh(a.start_gpn);
    a.npages = ntohl(a.npages); a.first_seq = ntohl(a.first_seq); a.total_pages = ntohl(a.total_pages);
    int st = alloc_exec(m->h.type, m->h.flags, &a, &gpn, &info, &q);
    if (m->h.type == M_ALLOC_ABORT) return st;
    if (st) { net_send(m->h.src, M_ALLOC_REPLY, 0, m->h.txn_id, 0, st, NULL, 0); return st; }
    if (m->h.type == M_ALLOC_FREE || m->h.type == M_ALLOC_FIND) {
        alloc_info_t w = {htonl(info.alloc_id), htonl(info.total_pages), htonl(info.ext_pages), htonl(info.first_seq)};
        net_send(m->h.src, M_ALLOC_REPLY, gpn, m->h.txn_id, 0, 0, &w, sizeof w);
    } else {
        if (m->h.type != M_ALLOC_QUERY) { q.free_pages = G.free_pages; }
        alloc_reply_t w = {htonl(q.largest_free_run), htonl(q.free_pages), htonl(q.free_head), htonl(q.free_tail)};
        net_send(m->h.src, M_ALLOC_REPLY, m->h.type == M_ALLOC_RESERVE ? gpn : a.start_gpn, m->h.txn_id, 0, 0, &w, sizeof w);
    }
    return st;
}

/* operación sobre el nodo 'node' (propio: directa; remoto: RPC) */
static int do_ext(int node, uint8_t type, uint16_t flags, alloc_reserve_t a, uint64_t *gpn, alloc_info_t *info, alloc_reply_t *q) {
    if (node == G.self) {
        pthread_mutex_lock(&G.big); int st = alloc_exec(type, flags, &a, gpn, info, q); pthread_mutex_unlock(&G.big); return st; }
    if (peer_state(node) != ND_ONLINE) return DSM_E_NODE_DOWN;
    alloc_reserve_t w = a; ar_swap(&w);
    if (type == M_ALLOC_ABORT) return net_send(node, type, 0, 0, 0, 0, &w, sizeof w);
    msg_t *rep = NULL; int r = rpc_call(node, type, *gpn, flags, &w, sizeof w, &rep);
    if (r) return r;
    int st = rep->h.status;
    if (!st) {
        *gpn = rep->h.gpn;
        if (info && rep->h.length == sizeof *info && (type == M_ALLOC_FREE || type == M_ALLOC_FIND)) { memcpy(info, rep->pl, sizeof *info); info_swap(info); }
        if (q && rep->h.length == sizeof *q && (type == M_ALLOC_QUERY)) { memcpy(q, rep->pl, sizeof *q); rep_swap(q); }
    }
    msg_free(rep); return st;
}
static alloc_reserve_t tmpl(uint32_t id, uint32_t total, const char *tag) {
    alloc_reserve_t a; memset(&a, 0, sizeof a); a.alloc_id = id; a.owner_pid = getpid(); a.total_pages = total; a.owner_node = G.self;
    if (tag) strncpy(a.tag, tag, DSM_TAG_LEN - 1);
    return a;
}
static int single_alloc(int node, uint32_t np, const char *tag, uint32_t id, uint64_t *gpn_out) {
    alloc_reserve_t a = tmpl(id, np, tag); a.npages = np; uint64_t g = 0;
    int st = do_ext(node, M_ALLOC_RESERVE, 0, a, &g, NULL, NULL); if (st) return st;
    a.start_gpn = g; st = do_ext(node, M_ALLOC_COMMIT, 0, a, &g, NULL, NULL);
    if (st) { do_ext(node, M_ALLOC_ABORT, 0, a, &g, NULL, NULL); return st; }
    *gpn_out = g; return 0;
}

/* Asignación que cruza segmentos: cola de un nodo k + segmentos completos + cabeza del nodo m. */
static int span_alloc(uint32_t np, const char *tag, uint64_t *gpn_out) {
    uint32_t n = G.cfg.n_nodes, S = G.S; alloc_reply_t qi[DSM_MAX_NODES]; bool ok[DSM_MAX_NODES] = {0};
    for (uint32_t i = 0; i < n; i++) { uint64_t g = 0; ok[i] = do_ext(i, M_ALLOC_QUERY, 0, tmpl(0, 0, NULL), &g, NULL, &qi[i]) == 0; }
    uint32_t id = new_alloc_id();
    for (uint32_t k = 0; k < n; k++) {
        if (!ok[k] || qi[k].free_tail < 1) continue;
        for (uint32_t m = k + 1; m < n; m++) {
            uint32_t mid = m - k - 1; bool good = ok[m] && qi[m].free_head >= 1;
            for (uint32_t x = k + 1; x < m && good; x++) if (!ok[x] || qi[x].free_head < S) good = false;
            if (!good) continue;
            int64_t rest = (int64_t)np - (int64_t)mid * S;                     /* páginas para la cola de k y la cabeza de m */
            int64_t hm = qi[m].free_head < S ? qi[m].free_head : S;
            int64_t lo = rest - hm; if (lo < 1) lo = 1;
            int64_t hi = rest - 1; if (hi > (int64_t)qi[k].free_tail) hi = qi[k].free_tail;
            if (lo > hi) continue;
            uint32_t a_pg = (uint32_t)hi, b_pg = (uint32_t)(rest - hi);
            struct { uint32_t node; uint64_t gpn; uint32_t n; uint32_t seq; } ex[DSM_MAX_NODES]; int ne = 0; uint32_t seq = 0;
            ex[ne++] = (typeof(ex[0])){k, (uint64_t)k * S + S - a_pg, a_pg, seq}; seq += a_pg;
            for (uint32_t x = k + 1; x < m; x++) { ex[ne++] = (typeof(ex[0])){x, (uint64_t)x * S, S, seq}; seq += S; }
            ex[ne++] = (typeof(ex[0])){m, (uint64_t)m * S, b_pg, seq};
            int done = 0, st = 0;
            for (; done < ne; done++) {
                alloc_reserve_t a = tmpl(id, np, tag); a.npages = ex[done].n; a.start_gpn = ex[done].gpn; a.first_seq = ex[done].seq; uint64_t g = ex[done].gpn;
                st = do_ext(ex[done].node, M_ALLOC_RESERVE, F_EXACT, a, &g, NULL, NULL); if (st) break; }
            if (st) { for (int i = 0; i < done; i++) { alloc_reserve_t a = tmpl(id, np, tag); a.npages = ex[i].n; a.start_gpn = ex[i].gpn; uint64_t g = 0; do_ext(ex[i].node, M_ALLOC_ABORT, 0, a, &g, NULL, NULL); } continue; }
            for (int i = 0; i < ne; i++) {
                alloc_reserve_t a = tmpl(id, np, tag); a.npages = ex[i].n; a.start_gpn = ex[i].gpn; a.first_seq = ex[i].seq; uint64_t g = ex[i].gpn;
                st = do_ext(ex[i].node, M_ALLOC_COMMIT, 0, a, &g, NULL, NULL);
                if (st) { for (int j = i; j < ne; j++) { alloc_reserve_t b = tmpl(id, np, tag); b.npages = ex[j].n; b.start_gpn = ex[j].gpn; do_ext(ex[j].node, M_ALLOC_ABORT, 0, b, &g, NULL, NULL); } return st; }
            }
            LOG(2, "asignación de %u págs repartida en %d nodos (inicio gpn %lu)", np, ne, (unsigned long)ex[0].gpn);
            *gpn_out = ex[0].gpn; return 0;
        }
    }
    return DSM_E_NO_MEM;
}

void *dsm_alloc_ex(size_t size, const dsm_alloc_attr_t *attr) {
    if (!G.inited) { dsm_set_errno(DSM_E_NOT_INIT); return NULL; }
    if (size == 0 || size > (size_t)G.S * G.P * G.cfg.n_nodes) { dsm_set_errno(DSM_E_INVAL); return NULL; }
    uint32_t np = (size + G.P - 1) / G.P; dsm_place_t pl = attr ? attr->place : DSM_PLACE_LOCAL_FIRST;
    const char *tag = attr ? attr->tag : NULL; uint64_t gpn = 0; int r = DSM_E_NO_MEM; uint32_t id = new_alloc_id();
    if (pl == DSM_PLACE_NODE) {
        int h = attr->node_hint;
        if (h < 0 || h >= (int)G.cfg.n_nodes) { dsm_set_errno(DSM_E_INVAL); return NULL; }
        r = (h == G.self || peer_state(h) == ND_ONLINE) ? single_alloc(h, np, tag, id, &gpn) : DSM_E_NODE_DOWN;
    } else {
        if (pl == DSM_PLACE_LOCAL_FIRST && np <= G.S) { r = single_alloc(G.self, np, tag, id, &gpn); }
        if (r && np <= G.S) {                                        /* candidatos por espacio libre decreciente */
            bool tried[DSM_MAX_NODES] = {0}; if (pl == DSM_PLACE_LOCAL_FIRST) tried[G.self] = true;
            for (uint32_t k = 0; k < G.cfg.n_nodes; k++) {
                int best = -1; uint32_t bf = 0;
                pthread_mutex_lock(&G.peer_mu);
                for (uint32_t j = 0; j < G.cfg.n_nodes; j++) if ((int)j != G.self && !tried[j] && G.peers[j].state == ND_ONLINE && G.peers[j].free_pages >= np && G.peers[j].free_pages >= bf) { best = j; bf = G.peers[j].free_pages; }
                pthread_mutex_unlock(&G.peer_mu);
                if (pl == DSM_PLACE_MOST_FREE && !tried[G.self] && __atomic_load_n(&G.free_pages, __ATOMIC_RELAXED) >= np && (best < 0 || G.free_pages >= bf)) {
                    tried[G.self] = true; r = single_alloc(G.self, np, tag, id, &gpn); if (!r) break; continue; }
                if (best < 0) break;
                tried[best] = true;
                r = single_alloc(best, np, tag, id, &gpn); if (!r) break;
            }
        }
        if (r) r = span_alloc(np, tag, &gpn);                         /* ningún segmento basta: se reparte entre nodos contiguos */
    }
    if (r) { dsm_set_errno(r); LOG(1, "dsm_alloc(%zu) falló: %s", size, dsm_strerror(r)); return NULL; }
    LOG(2, "dsm_alloc(%zu) -> gpn %lu (%u págs, hogar %lu)", size, (unsigned long)gpn, np, (unsigned long)(gpn / G.S));
    return G.app + gpn * G.P;
}
void *dsm_alloc(size_t size, const char *tag) { dsm_alloc_attr_t a = {DSM_PLACE_LOCAL_FIRST, -1, tag}; return dsm_alloc_ex(size, &a); }

/* libera la asignación que empieza en p (todos sus tramos, en los nodos que los alojan) */
dsm_err_t dsm_free(void *p) {
    if (!G.inited) return DSM_E_NOT_INIT;
    uint8_t *a = p; if (a < G.app || a >= G.app + G.gas_bytes || (uint64_t)(a - G.app) % G.P) return DSM_E_INVAL;
    uint64_t gpn = (a - G.app) / G.P; int64_t remaining = -1; uint32_t seq = 0;
    do {
        uint32_t home = gpn / G.S; if (home >= G.cfg.n_nodes) return DSM_E_NOT_ALLOC;
        alloc_reserve_t q = tmpl(0, 0, NULL); q.start_gpn = gpn; q.first_seq = seq; alloc_info_t info = {0}; uint64_t g = gpn;
        int st = do_ext(home, M_ALLOC_FREE, 0, q, &g, &info, NULL); if (st) return st;
        if (remaining < 0) remaining = info.total_pages;
        remaining -= info.ext_pages; gpn += info.ext_pages; seq += info.ext_pages;
    } while (remaining > 0);
    return 0;
}
/* busca por etiqueta en todo el sistema */
void *dsm_find(const char *tag, size_t *size) {
    if (!G.inited || !tag || !*tag) { dsm_set_errno(DSM_E_INVAL); return NULL; }
    for (uint32_t i = 0; i < G.cfg.n_nodes; i++) {
        alloc_reserve_t q = tmpl(0, 0, tag); alloc_info_t info = {0}; uint64_t g = 0;
        if (do_ext(i, M_ALLOC_FIND, 0, q, &g, &info, NULL) == 0) { if (size) *size = (size_t)info.total_pages * G.P; return G.app + g * G.P; }
    }
    dsm_set_errno(DSM_E_NOT_ALLOC); return NULL;
}

/* ---------- lectura/escritura protegidas ---------- */
static dsm_err_t acquire_range(const void *p, size_t n, int access) {
    uint8_t *a = (uint8_t *)p;
    if (!G.inited) return DSM_E_NOT_INIT;
    if (a < G.app || a + n > G.app + G.gas_bytes || a + n < a) return DSM_E_INVAL;
    if (!n) return 0;
    uint64_t g0 = (a - G.app) / G.P, g1 = (a + n - 1 - G.app) / G.P;
    for (uint64_t g = g0; g <= g1; g++) {
        int s = G.pt[g].state;
        if ((access == DSM_READ && (s == PS_S || s == PS_M)) || (access == DSM_WRITE && s == PS_M)) continue;
        int r = do_fault(g, access); if (r) return r;
    }
    return 0;
}
dsm_err_t dsm_read(void *dst, const void *src, size_t n) { int r = acquire_range(src, n, DSM_READ); if (r) return r; memcpy(dst, src, n); return 0; }
dsm_err_t dsm_write(void *dst, const void *src, size_t n) { int r = acquire_range(dst, n, DSM_WRITE); if (r) return r; memcpy(dst, src, n); return 0; }

/* ---------- consulta de estado ---------- */
int dsm_node_id(void) { return G.self; }
int dsm_node_count(void) { return G.cfg.n_nodes; }
int dsm_app_nodes(void) { return G.cfg.app_nodes; }
dsm_err_t dsm_node_info(int n, dsm_node_info_t *o) {
    if (!G.inited || n < 0 || n >= (int)G.cfg.n_nodes) return DSM_E_INVAL;
    pthread_mutex_lock(&G.peer_mu); node_info_t *p = &G.peers[n]; memset(o, 0, sizeof *o);
    o->node_id = n; o->state = p->state; inet_ntop(AF_INET, &p->ip4, o->ip, sizeof o->ip);
    o->port_data = p->port_data; o->port_hb = p->port_hb; o->port_ctl = p->port_ctl; o->port_http = p->port_http;
    o->mem_pages = G.S; o->free_pages = n == G.self ? G.free_pages : p->free_pages; o->resident_pages = p->resident_pages;
    o->last_hb_ms = n == G.self ? 0 : now_ms() - p->last_hb_ms; pthread_mutex_unlock(&G.peer_mu); return 0;
}
dsm_err_t dsm_get_stats(dsm_stats_t *o) {
    if (!G.inited) return DSM_E_NOT_INIT;
    *o = G.st; uint64_t nf = o->read_faults + o->write_faults + o->upgrade_faults;
    o->fault_lat_us_avg = nf ? o->fault_lat_us_avg / nf : 0;
    memset(&o->pages_I, 0, 6 * sizeof(uint32_t));
    pthread_mutex_lock(&G.big);
    for (uint64_t g = 0; g < G.total_pages; g++) { int s = G.pt[g].state; if (s == PS_M) o->pages_M++; else if (s == PS_S) o->pages_S++; }
    o->pages_I = (uint32_t)(G.total_pages - o->pages_M - o->pages_S);
    o->pages_home_free = G.free_pages; o->pages_home_alloc = G.S - G.free_pages; pthread_mutex_unlock(&G.big);
    uint64_t lo = (uint64_t)G.self * G.S, hi = lo + G.S; uint32_t res = 0;
    for (uint64_t g = 0; g < G.total_pages; g++) if ((g < lo || g >= hi) && (G.pt[g].state == PS_S || G.pt[g].state == PS_M)) res++;
    o->pages_resident = res; o->uptime_s = (now_ms() - G.start_ms) / 1000; return 0;
}

dsm_err_t dsm_wait_nodes(int n, int timeout_ms) {
    uint64_t end = now_ms() + timeout_ms;
    for (;;) {
        int c = 0; for (uint32_t j = 0; j < G.cfg.n_nodes; j++) if ((int)j != G.self && peer_state(j) == ND_ONLINE) c++;
        if (c >= n) return 0;
        if (now_ms() > end) return DSM_E_TIMEOUT;
        struct timespec t = {0, 20 * 1000000L}; nanosleep(&t, NULL);
    }
}

/* ---------- ciclo de vida ---------- */
static int guess_node_id(void) {
    struct ifaddrs *ifa, *p; int found = -1, cnt = 0;
    if (getifaddrs(&ifa)) return -1;
    for (p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        uint32_t ip = ((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr;
        for (uint32_t j = 0; j < G.cfg.n_nodes; j++) if (G.cfg.nodes[j].ip4 == ip) { found = j; cnt++; }
    }
    freeifaddrs(ifa); return cnt == 1 ? found : -1;
}

dsm_err_t dsm_init(const char *conf_path, int node_id, const dsm_options_t *opts) {
    if (G.inited) return DSM_E_ALREADY;
    memset(&G, 0, sizeof G); G.start_ms = now_ms(); char err[256];
    if (!conf_path) conf_path = getenv("DSM_CONF");
    if (!conf_path) conf_path = "./dsm.conf";
    if (cfg_load(conf_path, &G.cfg, &G.cfg_crc, err, sizeof err)) { fprintf(stderr, "DSM: %s\n", err); return DSM_E_CONFIG; }
    G.verbose = opts ? opts->verbose : 1; if (getenv("DSM_VERBOSE")) G.verbose = atoi(getenv("DSM_VERBOSE")); G.max_threads = opts && opts->max_app_threads > 0 ? opts->max_app_threads : G.cfg.max_app_threads;
    if (G.max_threads > 1024) G.max_threads = 1024;
    if (opts && opts->log_path) G.logf = fopen(opts->log_path, "a");
    if (node_id < 0) node_id = guess_node_id();
    if (node_id < 0 || node_id >= (int)G.cfg.n_nodes) { fprintf(stderr, "DSM: node_id inválido o ambiguo (con varios nodos en una IP indique node_id)\n"); return DSM_E_INVAL; }
    G.self = node_id; G.P = G.cfg.page_size; G.S = G.cfg.node_mem_pages; G.total_pages = (uint64_t)G.cfg.max_nodes * G.S;
    G.gas_bytes = G.total_pages * G.P; G.incarnation = (uint32_t)(time(NULL) ^ (getpid() << 8)); G.free_pages = G.S;

    G.memfd = memfd_create("dsm-node", MFD_CLOEXEC);
    if (G.memfd < 0) { LOG(0, "memfd_create: %s", strerror(errno)); return DSM_E_IO; }   /* TODO E3: respaldo shm_open */
    if (ftruncate(G.memfd, G.gas_bytes)) { LOG(0, "ftruncate: %s", strerror(errno)); return DSM_E_IO; }
    G.app = mmap((void *)G.cfg.gas_base, G.gas_bytes, PROT_NONE, MAP_SHARED | MAP_FIXED_NOREPLACE | MAP_NORESERVE, G.memfd, 0);
    if (G.app == MAP_FAILED || (uint64_t)G.app != G.cfg.gas_base) {
        LOG(0, "no se pudo reservar la ventana en 0x%lx (¿dirección ocupada? cambie gas_base en la configuración)", (unsigned long)G.cfg.gas_base); return DSM_E_IO; }
    G.sys = mmap(NULL, G.gas_bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, G.memfd, 0);
    if (G.sys == MAP_FAILED) { LOG(0, "mmap vista de sistema: %s", strerror(errno)); return DSM_E_IO; }
    G.pt = calloc(G.total_pages, sizeof(local_pte_t)); G.dir = calloc(G.S, sizeof(dir_entry_t)); G.wait_head = calloc(G.total_pages, 4);
    G.pend = calloc(G.total_pages, 4); G.allocs = calloc(G.cfg.max_allocs, sizeof(alloc_entry_t));
    if (!G.pt || !G.dir || !G.wait_head || !G.pend || !G.allocs) return DSM_E_NO_MEM;

    G.running = 1; install_segv();
    if (pager_start() || member_init() || net_start()) return DSM_E_IO;
    member_start(); ctl_start(); if (G.cfg.http_enable) http_start(); G.inited = 1;
    LOG(1, "listo: P=%zu S=%u págs/nodo, ventana 0x%lx (%lu MiB virtuales), puertos %u/%u/%u, crc config %08x",
        G.P, G.S, (unsigned long)G.cfg.gas_base, (unsigned long)(G.gas_bytes >> 20), cfg_port(&G.cfg, 0, G.self), cfg_port(&G.cfg, 1, G.self), cfg_port(&G.cfg, 2, G.self), G.cfg_crc);
    return 0;
}

dsm_err_t dsm_finalize(void) {
    if (!G.inited) return DSM_E_NOT_INIT;
    pager_flush();                                   /* páginas M ajenas vuelven a su hogar antes de salir */
    member_stop(); G.running = 0; pager_stop(); net_stop();
    G.inited = 0; LOG(1, "finalizado"); return 0;
}
