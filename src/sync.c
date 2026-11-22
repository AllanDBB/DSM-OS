/* sync.c — candados y barreras globales.
 * Cada objeto (id) lo administra el nodo id % n_nodes. El administrador vive en el hilo pager
 * (se ejecuta con G.big tomado), de modo que no necesita sincronización propia.
 * Los clientes usan RPC síncrono (rpc_call_ex) con tiempo límite sync_timeout_ms. */
#include "internal.h"
#include <arpa/inet.h>

#define MAX_SYNC 256                 /* objetos activos a la vez por administrador; se liberan al quedar sin uso */
#define MAX_WAIT 128
typedef struct { uint8_t node; uint32_t txn; } waiter_t_;
typedef struct {
    uint32_t id; uint8_t used, type, held, holder; uint32_t target; int nwait; waiter_t_ w[MAX_WAIT];
} sync_t;
static sync_t tab[MAX_SYNC];
enum { S_LOCK = 1, S_BARRIER = 2 };

static void sm_hton(sync_msg_t *s) { s->sync_id = htonl(s->sync_id); s->count = htonl(s->count); s->generation = htonl(s->generation); s->waiter_node = htons(s->waiter_node); }
static void sm_ntoh(sync_msg_t *s) { sm_hton(s); }

static sync_t *find(uint32_t id, int type) {
    for (int i = 0; i < MAX_SYNC; i++) if (tab[i].used && tab[i].id == id && tab[i].type == type) return &tab[i];
    return NULL;
}
static sync_t *get(uint32_t id, int type) {
    sync_t *free_slot = NULL;
    for (int i = 0; i < MAX_SYNC; i++) {
        if (tab[i].used && tab[i].id == id && tab[i].type == type) return &tab[i];       /* candados y barreras: espacios de ids separados */
        if (!tab[i].used && !free_slot) free_slot = &tab[i];
    }
    if (!free_slot) return NULL;
    memset(free_slot, 0, sizeof *free_slot); free_slot->used = 1; free_slot->id = id; free_slot->type = type; return free_slot;
}
static void reply(int node, uint8_t type, uint32_t id, uint32_t txn, uint16_t flags, int status) {
    sync_msg_t r = {.sync_id = id}; sm_hton(&r); net_send(node, type, 0, txn, flags, status, &r, sizeof r);
}
static void grant_next(sync_t *s) {
    if (s->nwait > 0) {
        waiter_t_ w = s->w[0]; memmove(&s->w[0], &s->w[1], (s->nwait - 1) * sizeof w); s->nwait--;
        s->held = 1; s->holder = w.node; reply(w.node, M_LOCK_GRANT, s->id, w.txn, F_LAST, 0);
    } else { s->held = 0; s->used = 0; }           /* libre y sin espera: la entrada se recicla */
}

void sync_handle_msg(msg_t *m) {
    sync_msg_t sm; int src = m->h.src; uint32_t txn = m->h.txn_id;
    if (m->h.length != sizeof sm) { LOG(0, "mensaje de sincronización inválido"); return; }
    memcpy(&sm, m->pl, sizeof sm); sm_ntoh(&sm);
    if (m->h.type == M_LOCK_ACQUIRE) {
        sync_t *s = get(sm.sync_id, S_LOCK);
        if (!s) { LOG(0, "tabla de candados llena (%d)", MAX_SYNC); reply(src, M_LOCK_GRANT, sm.sync_id, txn, 0, DSM_E_NO_MEM); return; }
        if (!s->held) { s->held = 1; s->holder = src; reply(src, M_LOCK_GRANT, s->id, txn, F_LAST, 0); }
        else if (s->nwait < MAX_WAIT) { s->w[s->nwait].node = src; s->w[s->nwait].txn = txn; s->nwait++; }
        else reply(src, M_LOCK_GRANT, s->id, txn, 0, DSM_E_BUSY);
    } else if (m->h.type == M_LOCK_RELEASE) {
        sync_t *s = find(sm.sync_id, S_LOCK);
        if (!s || !s->held || s->holder != src) { if (txn) reply(src, M_LOCK_GRANT, sm.sync_id, txn, 0, DSM_E_NOT_OWNER); return; }
        grant_next(s); if (txn) reply(src, M_LOCK_GRANT, s->id, txn, 0, 0);
    } else if (m->h.type == M_BARRIER_ARRIVE) {
        sync_t *s = get(sm.sync_id, S_BARRIER);
        if (!s || sm.count == 0 || sm.count > MAX_WAIT || s->nwait >= MAX_WAIT) {
            if (s && !s->nwait) s->used = 0;
            reply(src, M_BARRIER_RELEASE, sm.sync_id, txn, 0, !s ? DSM_E_NO_MEM : sm.count == 0 || sm.count > MAX_WAIT ? DSM_E_INVAL : DSM_E_BUSY); return; }
        if (s->nwait == 0) s->target = sm.count;
        else if (sm.count != s->target) { reply(src, M_BARRIER_RELEASE, s->id, txn, 0, DSM_E_INVAL); return; }
        s->w[s->nwait].node = src; s->w[s->nwait].txn = txn; s->nwait++;
        if ((uint32_t)s->nwait == s->target) {
            for (int i = 0; i < s->nwait; i++) reply(s->w[i].node, M_BARRIER_RELEASE, s->id, s->w[i].txn, 0, 0);
            s->nwait = 0; s->used = 0; }
    }
}

/* un GRANT llegó cuando el cliente ya se rindió (tiempo agotado): se devuelve el candado */
void sync_late_grant(msg_t *m) {
    if (!(m->h.flags & F_LAST) || m->h.status != 0 || m->h.length != sizeof(sync_msg_t)) return;
    sync_msg_t sm; memcpy(&sm, m->pl, sizeof sm); sm_ntoh(&sm);
    LOG(1, "candado %u concedido tarde: se devuelve", sm.sync_id);
    sm_hton(&sm); net_send(m->h.src, M_LOCK_RELEASE, 0, 0, 0, 0, &sm, sizeof sm);
}

void sync_node_down(int n) {
    for (int i = 0; i < MAX_SYNC; i++) {
        sync_t *s = &tab[i]; if (!s->used) continue;
        int keep = 0, had = 0;
        for (int j = 0; j < s->nwait; j++) { if (s->w[j].node == n) had = 1; else s->w[keep++] = s->w[j]; }
        if (s->type == S_LOCK) { s->nwait = keep; if (s->held && s->holder == n) { LOG(1, "candado %u liberado: lo tenía el nodo %d caído", s->id, n); grant_next(s); } }
        else if (had) {                                                    /* barrera con un participante caído: no puede completarse */
            for (int j = 0; j < keep; j++) reply(s->w[j].node, M_BARRIER_RELEASE, s->id, s->w[j].txn, 0, DSM_E_NODE_DOWN);
            s->nwait = 0; s->used = 0; }
    }
}

/* ---------------- API ---------------- */
static int sync_rpc(uint32_t id, uint8_t type, uint32_t count, uint32_t timeout) {
    if (!G.inited) return DSM_E_NOT_INIT;
    int mgr = id % G.cfg.n_nodes;
    if (!node_alive(mgr)) return DSM_E_NODE_DOWN;
    sync_msg_t sm = {.sync_id = id, .count = count, .waiter_node = G.self}; sm_hton(&sm); msg_t *rep = NULL;
    int r = rpc_call_ex(mgr, type, 0, 0, &sm, sizeof sm, &rep, timeout);
    if (r) return r;
    r = rep->h.status; msg_free(rep); return r;
}
dsm_err_t dsm_lock(uint32_t id) { return sync_rpc(id, M_LOCK_ACQUIRE, 0, G.cfg.sync_timeout_ms); }
dsm_err_t dsm_unlock(uint32_t id) { return sync_rpc(id, M_LOCK_RELEASE, 0, G.cfg.txn_timeout_ms); }
dsm_err_t dsm_barrier(uint32_t id, int participants) {
    if (participants < 1) return DSM_E_INVAL;
    return sync_rpc(id, M_BARRIER_ARRIVE, participants, G.cfg.sync_timeout_ms);
}
