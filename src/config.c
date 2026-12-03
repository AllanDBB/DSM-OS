#include "internal.h"
#include <netdb.h>
#include <arpa/inet.h>
#include <ctype.h>

static uint64_t parse_size(const char *v) {
    char *e; unsigned long long n = strtoull(v, &e, 0);
    switch (*e) { case 'k': case 'K': n <<= 10; break; case 'm': case 'M': n <<= 20; break;
                  case 'g': case 'G': n <<= 30; break; default: break; }
    return n;
}
static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s); while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}
uint16_t cfg_port(const dsm_config_t *c, int kind, int node) {
    return (uint16_t)(c->port_base + kind * c->max_nodes + node);
}

int cfg_load(const char *path, dsm_config_t *c, uint32_t *crc, char *err, size_t errn) {
    FILE *f = fopen(path, "r");
    if (!f) { snprintf(err, errn, "no se puede abrir %s: %s", path, strerror(errno)); return -1; }
    memset(c, 0, sizeof *c);
    c->page_size = 4096; c->max_nodes = 16; c->cache_pages = 8192; c->gas_base = 0x200000000000ULL;
    c->port_base = 52000; c->hb_interval_ms = 1000; c->hb_timeout_ms = 3500; c->connect_timeout_ms = 1000;
    c->rejoin_retry_ms = 500; c->txn_timeout_ms = 3000; c->alloc_reserve_timeout_ms = 5000; c->min_hold_us = 200;
    c->sync_timeout_ms = 120000; c->max_msg = 65536; c->tx_queue_max = 1024; c->max_app_threads = 64; c->app_nodes = 1; c->max_allocs = 1024; c->max_retries = 3;
    c->repl_factor = 1; strcpy(c->bind_addr, "0.0.0.0"); strcpy(c->http_bind, "127.0.0.1");
    uint64_t node_mem = 64ULL << 20; int in_nodes = 0; char line[256]; int ln = 0;
    char canon[4096]; size_t cl = 0; uint8_t seen[DSM_MAX_NODES] = {0};                   /* texto canónico para el CRC */
    while (fgets(line, sizeof line, f)) {
        ln++; char *h = strchr(line, '#'); if (h) *h = 0; char *s = trim(line); if (!*s) continue;
        if (*s == '[') { in_nodes = !strncmp(s, "[nodes]", 7); continue; }
        char *eq = strchr(s, '='); if (!eq) { snprintf(err, errn, "%s:%d: línea inválida", path, ln); fclose(f); return -1; }
        *eq = 0; char *k = trim(s), *v = trim(eq + 1);
        if (in_nodes) {                                    /* "id = host" o un rango "a-b = host" (varios procesos en una computadora) */
            int id0 = atoi(k), id1 = id0; char *dash = strchr(k, '-'); if (dash) id1 = atoi(dash + 1);
            if (id0 < 0 || id1 < id0 || id1 >= DSM_MAX_NODES) { snprintf(err, errn, "%s:%d: node_id fuera de rango", path, ln); fclose(f); return -1; }
            struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res;
            if (getaddrinfo(v, NULL, &hints, &res)) { snprintf(err, errn, "%s:%d: no resuelve %s", path, ln, v); fclose(f); return -1; }
            uint32_t ip4 = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr; freeaddrinfo(res);
            for (int id = id0; id <= id1; id++) {
                c->nodes[id].ip4 = ip4; snprintf(c->nodes[id].host, DSM_HOST_LEN, "%s", v);
                if ((uint32_t)id + 1 > c->n_nodes) c->n_nodes = id + 1;
                if (seen[id]++) { snprintf(err, errn, "%s:%d: nodo %d repetido", path, ln, id); fclose(f); return -1; }
                if (cl < sizeof canon) cl += snprintf(canon + cl, sizeof canon - cl, "node%d=%s\n", id, v);
            }
            continue;
        }
        int local = 0;
        if      (!strcmp(k, "page_size")) c->page_size = parse_size(v);
        else if (!strcmp(k, "node_mem")) node_mem = parse_size(v);
        else if (!strcmp(k, "max_nodes")) c->max_nodes = atoi(v);
        else if (!strcmp(k, "cache_pages")) c->cache_pages = atoi(v);
        else if (!strcmp(k, "gas_base")) c->gas_base = strtoull(v, 0, 0);
        else if (!strcmp(k, "port_base")) c->port_base = atoi(v);
        else if (!strcmp(k, "hb_interval_ms")) c->hb_interval_ms = atoi(v);
        else if (!strcmp(k, "hb_timeout_ms")) c->hb_timeout_ms = atoi(v);
        else if (!strcmp(k, "connect_timeout_ms")) c->connect_timeout_ms = atoi(v);
        else if (!strcmp(k, "rejoin_retry_ms")) c->rejoin_retry_ms = atoi(v);
        else if (!strcmp(k, "txn_timeout_ms")) c->txn_timeout_ms = atoi(v);
        else if (!strcmp(k, "alloc_reserve_timeout_ms")) c->alloc_reserve_timeout_ms = atoi(v);
        else if (!strcmp(k, "min_hold_us")) c->min_hold_us = atoi(v);
        else if (!strcmp(k, "max_msg")) c->max_msg = atoi(v);
        else if (!strcmp(k, "sync_timeout_ms")) c->sync_timeout_ms = atoi(v);
        else if (!strcmp(k, "max_allocs")) c->max_allocs = atoi(v);
        else if (!strcmp(k, "max_app_threads")) c->max_app_threads = atoi(v);
        else if (!strcmp(k, "app_nodes")) c->app_nodes = atoi(v);
        else if (!strcmp(k, "max_retries")) c->max_retries = atoi(v);
        else if (!strcmp(k, "msg_crc")) c->msg_crc = atoi(v);
        else if (!strcmp(k, "http_enable")) c->http_enable = atoi(v);
        else if (!strcmp(k, "repl_factor")) c->repl_factor = atoi(v);
        else if (!strcmp(k, "bind_addr")) { snprintf(c->bind_addr, 16, "%s", v); local = 1; }
        else if (!strcmp(k, "http_bind")) { snprintf(c->http_bind, 16, "%s", v); local = 1; }
        else { snprintf(err, errn, "%s:%d: clave desconocida '%s'", path, ln, k); fclose(f); return -1; }
        if (!local && cl < sizeof canon) cl += snprintf(canon + cl, sizeof canon - cl, "%s=%s\n", k, v);
    }
    fclose(f);
    long sys_page = sysconf(_SC_PAGESIZE);
    if (c->page_size < (uint32_t)sys_page || (c->page_size & (c->page_size - 1)) || c->page_size % sys_page)
        { snprintf(err, errn, "page_size inválido (potencia de 2, múltiplo de %ld)", sys_page); return -1; }
    if (node_mem == 0 || node_mem % c->page_size) { snprintf(err, errn, "node_mem debe ser múltiplo de page_size"); return -1; }
    c->node_mem_pages = (uint32_t)(node_mem / c->page_size);
    if (c->max_nodes < 1 || c->max_nodes > DSM_MAX_NODES) { snprintf(err, errn, "max_nodes fuera de rango"); return -1; }
    if (c->n_nodes < 1 || c->n_nodes > c->max_nodes) { snprintf(err, errn, "la lista [nodes] tiene %u nodos (max_nodes=%u)", c->n_nodes, c->max_nodes); return -1; }
    for (uint32_t i = 0; i < c->n_nodes; i++) if (!seen[i]) { snprintf(err, errn, "falta el nodo %u en [nodes] (los ids deben ser 0..%u sin huecos)", i, c->n_nodes - 1); return -1; }
    if (c->max_msg < c->page_size + 256) { snprintf(err, errn, "max_msg (%u) debe ser al menos page_size + 256", c->max_msg); return -1; }
    if (c->hb_timeout_ms <= c->hb_interval_ms) { snprintf(err, errn, "hb_timeout_ms debe ser mayor que hb_interval_ms"); return -1; }
    if (cl >= sizeof canon) cl = sizeof canon - 1;
    if (c->gas_base % c->page_size) { snprintf(err, errn, "gas_base no alineada a página"); return -1; }
    if ((uint32_t)c->port_base + 4u * c->max_nodes > 65535) { snprintf(err, errn, "port_base + 4*max_nodes excede 65535"); return -1; }
    if (c->app_nodes < 1 || c->app_nodes > c->n_nodes) { snprintf(err, errn, "app_nodes debe estar entre 1 y el número de nodos"); return -1; }
    if (c->max_app_threads < 1 || c->max_app_threads > 1024) { snprintf(err, errn, "max_app_threads fuera de rango"); return -1; }
    *crc = crc32_buf(0, canon, cl);
    return 0;
}
