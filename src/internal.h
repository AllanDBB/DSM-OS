#ifndef DSM_INTERNAL_H
#define DSM_INTERNAL_H
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <semaphore.h>
#include <time.h>
#include <stdbool.h>
#include "dsm.h"

typedef struct msg {                 /* mensaje en memoria, cabecera en orden de host */
    msg_hdr_t h; uint8_t *pl; struct msg *next; uint64_t due_ns;
} msg_t;

typedef struct {
    dsm_config_t cfg; int self; uint32_t cfg_crc, incarnation;
    uint32_t S; size_t P; uint64_t total_pages, gas_bytes;
    int verbose; FILE *logf; volatile int running; int inited;
    int memfd; uint8_t *app, *sys;
    local_pte_t *pt; dir_entry_t *dir; uint32_t *wait_head;
    pthread_mutex_t big;                           /* protege pt, dir, waiters, alloc */
    node_info_t peers[DSM_MAX_NODES]; pthread_mutex_t peer_mu, tx_mu[DSM_MAX_NODES];
    uint32_t free_pages;
    alloc_entry_t *allocs;                         /* tramos de asignaciones alojados en este nodo (bajo big) */
    uint32_t *pend; uint32_t npend;                /* inicio (ms) de cada falla pendiente; cuántas hay */
    dsm_stats_t st; uint64_t start_ms; int max_threads;
    int lfd_data, lfd_hb, lfd_ctl;
} dsm_g_t;
extern dsm_g_t G;

/* utilidades */
uint64_t now_ns(void); uint64_t now_ms(void);
int sem_wait_until(sem_t *s, uint64_t deadline_ns);   /* CLOCK_MONOTONIC; -1 y errno=ETIMEDOUT al vencer */
uint32_t crc32_buf(uint32_t crc, const void *buf, size_t n);
void dsm_log(int lvl, const char *fmt, ...);
#define LOG(l, ...) do { if (G.verbose >= (l)) dsm_log((l), __VA_ARGS__); } while (0)
#define ST_ADD(f, n) __atomic_add_fetch(&G.st.f, (n), __ATOMIC_RELAXED)

/* config.c */
int  cfg_load(const char *path, dsm_config_t *c, uint32_t *crc, char *err, size_t errn);
uint16_t cfg_port(const dsm_config_t *c, int kind, int node);   /* 0 datos,1 hb,2 ctl,3 http */

/* network.c */
int  net_start(void); void net_stop(void);
int  net_send(int dst, uint8_t type, uint64_t gpn, uint32_t txn, uint16_t flags, int16_t status,
              const void *pl, uint32_t len);
void inbound_push(msg_t *m);
msg_t *inbound_pop(void);
int inbound_pop_peek(void);
void msg_free(msg_t *m);
uint32_t next_txn(void);
int  rpc_call(int dst, uint8_t type, uint64_t gpn, uint16_t flags, const void *pl, uint32_t len, msg_t **reply);
int  rpc_call_ex(int dst, uint8_t type, uint64_t gpn, uint16_t flags, const void *pl, uint32_t len, msg_t **reply, uint32_t timeout_ms);
int  rpc_deliver(msg_t *m);
extern sem_t pager_sem;

int  wire_send(int fd, const msg_hdr_t *h, const void *pl, uint32_t len);
msg_t *wire_recv(int fd);
int  net_connect(uint32_t ip4, uint16_t port, int timeout_ms);
void net_spawn_reader(int fd, int kind, int out);
void dsm_set_errno(dsm_err_t e);

/* member.c */
int  member_init(void); int  member_start(void); void member_stop(void);
void member_on_hello(int fd, msg_t *m);
void member_on_hb(msg_t *m);
void member_on_goodbye(int src);
void member_tx_closed(int node, int fd);
void member_rx_closed(int node, int fd);
int  peer_state(int n);

/* pager.c / coherence.c */
int  pager_start(void); void pager_stop(void);
int  do_fault(uint64_t gpn, int access);             /* seguro desde manejador de señal */
void install_segv(void);
void coh_handle(msg_t *m);
void coh_try_deferred(void);
int64_t coh_next_due_ns(void);
int  alloc_handle_msg(msg_t *m);
void pager_flush(void);                              /* devuelve al hogar las páginas M al terminar */
bool node_alive(int n);
void member_notify_down(int node, int crashed);
void alloc_drop_owner(int node, int32_t pid);            /* con G.big: libera las asignaciones de un proceso que cayó */

/* sync.c: candados y barreras (el administrador de cada objeto es id % n_nodes) */
void sync_handle_msg(msg_t *m);
void sync_node_down(int node);
void sync_late_grant(msg_t *m);

/* ctl.c / http.c */
int  ctl_start(void);
int  ctl_query(int node, const char *cmd, FILE *out);   /* consulta el canal de control de cualquier nodo */
void ctl_run(const char *line, FILE *o);
int  http_start(void);
#endif
