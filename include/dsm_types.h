#ifndef DSM_TYPES_H
#define DSM_TYPES_H
#include <stdint.h>
#include <stdatomic.h>
#include <semaphore.h>
#include <sys/types.h>

#define DSM_MAX_NODES   32
#define DSM_PROTO_MAGIC 0x44534D31u   /* "DSM1" */
#define DSM_PROTO_VER   1
#define DSM_TAG_LEN     24
#define DSM_HOST_LEN    64

/* ---- cabecera de mensaje (32 B, orden de red) ---- */
typedef struct __attribute__((packed)) {
    uint32_t magic; uint8_t version; uint8_t type; uint8_t src; uint8_t dst;
    uint32_t length; uint32_t txn_id; uint64_t gpn;
    uint16_t flags; int16_t status; uint32_t crc32;
} msg_hdr_t;

/* ---- payloads ---- */
typedef struct __attribute__((packed)) {      /* PAGE_DATA, FETCH_DATA, PAGE_WRITEBACK */
    uint32_t version; uint8_t granted; uint8_t rsvd[3];
    uint32_t page_size; uint32_t copyset;
} page_data_t;

typedef struct __attribute__((packed)) {      /* HELLO / HELLO_ACK */
    uint8_t node_id; uint8_t arch; uint16_t proto_ver;
    uint32_t incarnation; uint32_t cfg_crc; uint32_t page_size;
    uint32_t mem_pages; uint32_t free_pages; uint32_t ip4;
    uint16_t port_data, port_hb, port_ctl, port_http; int32_t pid;
} hello_t;

typedef struct __attribute__((packed)) {      /* HEARTBEAT */
    uint32_t incarnation; uint32_t seq; uint32_t free_pages;
    uint32_t resident_pages; uint16_t load_permille; uint16_t rsvd; uint64_t ts_ms;
} heartbeat_t;

typedef struct __attribute__((packed)) {      /* ALLOC_RESERVE / COMMIT / ABORT / FREE / FIND */
    uint32_t alloc_id; int32_t owner_pid; uint64_t start_gpn;
    uint32_t npages; uint32_t first_seq; uint32_t total_pages;
    uint8_t owner_node; uint8_t policy; uint16_t rsvd;
    char tag[DSM_TAG_LEN];
} alloc_reserve_t;

typedef struct __attribute__((packed)) {      /* respuesta a ALLOC_FREE / ALLOC_FIND */
    uint32_t alloc_id; uint32_t total_pages; uint32_t ext_pages; uint32_t first_seq;
} alloc_info_t;

typedef struct __attribute__((packed)) {      /* ALLOC_REPLY */
    uint32_t largest_free_run; uint32_t free_pages; uint32_t free_head; uint32_t free_tail;
} alloc_reply_t;

typedef struct __attribute__((packed)) {      /* PT_REPLY: fila exportada */
    uint64_t gpn; uint8_t state, dstate, owner, flags;
    uint32_t copyset, alloc_id, seq, version;
} pt_row_t;

typedef struct __attribute__((packed)) {      /* LOCK_*, BARRIER_* */
    uint32_t sync_id; uint32_t count; uint32_t generation; uint16_t waiter_node; uint16_t rsvd;
} sync_msg_t;

typedef struct __attribute__((packed)) {      /* TASK_SPAWN (extra) */
    uint32_t task_id; uint32_t func_idx; uint32_t arg_len; uint32_t rsvd;
} task_spawn_t;

/* ---- tablas en memoria ---- */
typedef struct { uint8_t state; uint8_t flags; uint16_t waiters; uint32_t version; } local_pte_t;

typedef struct {
    uint32_t copyset; uint32_t version; uint32_t alloc_id; uint32_t seq;
    uint32_t ack_mask;                      /* nodos de los que se espera INVALIDATE_ACK */
    uint32_t wait_head; uint32_t cur_txn;
    uint8_t dstate; uint8_t owner; uint8_t busy; uint8_t cur_node; uint8_t cur_access; uint8_t rsvd[3];
} dir_entry_t;

typedef struct { uint32_t next; uint32_t txn_id; uint8_t node; uint8_t access; uint16_t flags; } pending_req_t;

typedef struct {                               /* un tramo (extent) de una asignación, alojado en este nodo */
    uint32_t alloc_id; int32_t owner_pid; uint64_t start_gpn; uint32_t npages;
    uint32_t total_pages; uint32_t first_seq;
    uint8_t owner_node; uint8_t flags; uint16_t rsvd; uint64_t create_ms; char tag[DSM_TAG_LEN];
} alloc_entry_t;

typedef struct {
    uint8_t node_id; uint8_t state; uint16_t rsvd; uint32_t ip4;
    uint16_t port_data, port_hb, port_ctl, port_http;
    uint32_t incarnation; uint32_t mem_pages; uint32_t free_pages; uint32_t resident_pages;
    uint64_t last_hb_ms; uint32_t last_hb_seq; int32_t pid;
    int fd_tx; int fd_hb_tx;
} node_info_t;

typedef struct {                               /* hilo -> pager */
    sem_t wake; _Atomic uint32_t state; int32_t status; uint64_t addr; uint64_t gpn;
    uint8_t access; uint8_t rsvd[7]; pid_t tid; uint32_t pad;
} fault_slot_t;

typedef struct { uint64_t gpn; uint32_t slot; uint8_t access; uint8_t rsvd[3]; } fault_req_t;

typedef struct {
    uint64_t read_faults, write_faults, upgrade_faults;
    uint64_t pages_sent, pages_recv, invalidates_sent, invalidates_recv;
    uint64_t fetches_sent, fetches_recv, evictions, writebacks;
    uint64_t msgs_tx, msgs_rx, bytes_tx, bytes_rx;
    uint64_t fault_lat_us_avg, fault_lat_us_max, retries, timeouts;
    uint32_t pages_I, pages_S, pages_M, pages_home_alloc;
    uint32_t pages_home_free, pages_resident, uptime_s, rsvd;
} dsm_stats_t;

typedef struct {
    uint32_t page_size; uint32_t node_mem_pages; uint32_t max_nodes; uint32_t cache_pages;
    uint64_t gas_base;
    uint16_t port_base; uint16_t hb_interval_ms; uint16_t hb_timeout_ms; uint16_t connect_timeout_ms;
    uint16_t rejoin_retry_ms; uint16_t txn_timeout_ms; uint16_t alloc_reserve_timeout_ms; uint16_t min_hold_us;
    uint32_t max_msg; uint32_t tx_queue_max;
    uint16_t max_app_threads; uint16_t max_allocs; uint32_t sync_timeout_ms;
    uint8_t max_retries; uint8_t msg_crc; uint8_t http_enable; uint8_t repl_factor;
    uint32_t n_nodes; uint32_t app_nodes; char bind_addr[16]; char http_bind[16];   /* app_nodes: nodos 0..app_nodes-1 son del monitor (apps) */
    struct { char host[DSM_HOST_LEN]; uint32_t ip4; } nodes[DSM_MAX_NODES];
} dsm_config_t;

/* ---- tipos de mensaje (sección 8.5 del diseño) ---- */
enum {
  M_HELLO=0x01, M_HELLO_ACK=0x02, M_GOODBYE=0x03, M_HEARTBEAT=0x04,
  M_PAGE_REQUEST=0x10, M_PAGE_DATA=0x11, M_PAGE_GRANT=0x12, M_INVALIDATE=0x13,
  M_INVALIDATE_ACK=0x14, M_FETCH=0x15, M_FETCH_DATA=0x16, M_PAGE_WRITEBACK=0x17,
  M_WRITEBACK_ACK=0x18, M_EVICT_NOTICE=0x19, M_PAGE_NACK=0x1F,
  M_ALLOC_RESERVE=0x20, M_ALLOC_REPLY=0x21, M_ALLOC_COMMIT=0x22, M_ALLOC_ABORT=0x23,
  M_ALLOC_QUERY=0x24, M_ALLOC_FREE=0x25, M_ALLOC_FIND=0x26,
  M_LOCK_ACQUIRE=0x30, M_LOCK_GRANT=0x31, M_LOCK_RELEASE=0x32, M_BARRIER_ARRIVE=0x33, M_BARRIER_RELEASE=0x34,
  M_NODE_DOWN=0x7E,   /* evento interno (no viaja por la red) */
  M_ERROR=0x7F
};
/* banderas */
#define F_WRITE     0x0001
#define F_HAVE_COPY 0x0002
#define F_DOWNGRADE 0x0004
#define F_INVALIDATE 0x0008
#define F_LAST      0x0010
#define F_EXACT     0x0040
#define F_DISCARD   0x0080   /* INVALIDATE: descartar incluso una copia M (liberación) */
/* estados locales y de directorio */
enum { PS_I=0, PS_S=1, PS_M=2, PS_IS_P=3, PS_IM_P=4, PS_SM_P=5, PS_MI_P=6 };
enum { DIR_FREE=0, DIR_RESERVED=1, DIR_SHARED=2, DIR_MODIFIED=3, DIR_LOST=4 };
enum { ND_OFFLINE=0, ND_JOINING=1, ND_ONLINE=2, ND_SUSPECT=3, ND_DOWN=4 };

#define SZ(t) _Static_assert(sizeof(t) > 0, #t)
_Static_assert(sizeof(msg_hdr_t)==32,"hdr");
_Static_assert(sizeof(local_pte_t)==8,"pte");
_Static_assert(sizeof(dir_entry_t)==36,"dir");
_Static_assert(sizeof(alloc_entry_t)==64,"alloc_entry");
_Static_assert(sizeof(alloc_reserve_t)==56,"alloc_reserve");
#endif
