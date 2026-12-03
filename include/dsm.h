/* dsm.h — API pública del DSM */
#ifndef DSM_H
#define DSM_H
#include <stddef.h>
#include <stdint.h>
#include "dsm_types.h"

typedef int32_t dsm_err_t;
enum { DSM_OK = 0, DSM_E_INVAL = -1, DSM_E_NO_MEM = -2, DSM_E_NO_RUN = -3, DSM_E_BUSY = -4,
       DSM_E_TIMEOUT = -5, DSM_E_NODE_DOWN = -6, DSM_E_NOT_ALLOC = -7, DSM_E_NOT_OWNER = -8,
       DSM_E_PROTO = -9, DSM_E_CONFIG = -10, DSM_E_NOT_INIT = -11, DSM_E_ALREADY = -12,
       DSM_E_IO = -13, DSM_E_VERSION = -14, DSM_E_LOST = -15 };

typedef enum { DSM_READ = 1, DSM_WRITE = 2 } dsm_access_t;
typedef enum { DSM_PLACE_LOCAL_FIRST = 0, DSM_PLACE_NODE = 1, DSM_PLACE_MOST_FREE = 2 } dsm_place_t;

typedef struct { int verbose; int max_app_threads; int http_enable; const char *log_path; } dsm_options_t;
typedef struct { dsm_place_t place; int node_hint; const char *tag; } dsm_alloc_attr_t;

typedef struct {
    int node_id; int state; char ip[16]; uint16_t port_data, port_hb, port_ctl, port_http;
    uint32_t mem_pages, free_pages, resident_pages; uint64_t last_hb_ms;
} dsm_node_info_t;

dsm_err_t   dsm_init(const char *conf_path, int node_id, const dsm_options_t *opts);
dsm_err_t   dsm_finalize(void);
dsm_err_t   dsm_wait_nodes(int n_peers, int timeout_ms);   /* espera n pares ONLINE */
void       *dsm_alloc(size_t size, const char *tag);
void       *dsm_alloc_ex(size_t size, const dsm_alloc_attr_t *attr);
dsm_err_t   dsm_free(void *p);                           /* p = inicio de una asignación */
void       *dsm_find(const char *tag, size_t *size);     /* busca en todo el sistema; size en bytes redondeados a página */
dsm_err_t   dsm_lock(uint32_t id);                       /* candado global (no recursivo) */
dsm_err_t   dsm_unlock(uint32_t id);
dsm_err_t   dsm_barrier(uint32_t id, int participants);  /* barrera entre 'participants' nodos */
dsm_err_t   dsm_read(void *dst, const void *src, size_t n);
dsm_err_t   dsm_write(void *dst, const void *src, size_t n);
dsm_err_t   dsm_errno(void);
const char *dsm_strerror(dsm_err_t e);
int         dsm_node_id(void);
int         dsm_node_count(void);
int         dsm_home_of(const void *p);                  /* nodo hogar de una dirección de la DSM (-1 si no es de la DSM) */
int         dsm_app_nodes(void);                         /* nodos 0..k-1 corren aplicaciones (monitor); el resto son de memoria */
dsm_err_t   dsm_node_info(int node, dsm_node_info_t *out);
dsm_err_t   dsm_get_stats(dsm_stats_t *out);
#endif
