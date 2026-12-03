/* monitor.h — utilidades comunes de las aplicaciones en el modelo monitor.
 *
 * Una sola computadora (el monitor) ejecuta la aplicación con varios hilos; las demás corren `memnode` y solo aportan
 * memoria. La aplicación reserva sus datos en los segmentos de los nodos de memoria (por turnos), así que cada acceso a
 * esos datos es una falla de página que se resuelve por la red con el protocolo MSI. */
#ifndef MONITOR_H
#define MONITOR_H
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int mon_me, mon_nn, mon_mem[32], mon_nmem, mon_next;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL (línea %d): ", __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
static double mon_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* Inicia el nodo del monitor y espera a que estén en línea todos los nodos de memoria de la configuración. */
static void mon_start(const char *conf, int me, int threads) {
    dsm_options_t o = {.verbose = 1, .max_app_threads = threads + 8};
    dsm_err_t e = dsm_init(conf, me, &o); CHECK(e == 0, "dsm_init: %s", dsm_strerror(e));
    mon_me = me; mon_nn = dsm_node_count();
    fprintf(stderr, "Monitor (nodo %d): esperando a %d nodo(s) de memoria...\n", me, mon_nn - 1);
    e = dsm_wait_nodes(mon_nn - 1, 300000);
    CHECK(e == 0, "no están en línea todos los nodos de memoria (¿corre ./lab.sh memoria en cada computadora?)");
    for (int i = 0; i < mon_nn; i++) if (i != me) mon_mem[mon_nmem++] = i;
    if (!mon_nmem) mon_mem[mon_nmem++] = me;              /* sin nodos de memoria: todo local */
    fprintf(stderr, "Monitor: %d nodo(s) de memoria en línea\n", mon_nmem);
}

/* Reserva en el siguiente nodo de memoria (por turnos). Si no cabe en ninguno, deja que el DSM la reparta entre nodos. */
static void *mon_alloc(size_t bytes, const char *tag) {
    void *p = NULL;
    for (int k = 0; k < mon_nmem && !p; k++) {
        int node = mon_mem[(mon_next + k) % mon_nmem];
        p = dsm_alloc_ex(bytes, &(dsm_alloc_attr_t){DSM_PLACE_NODE, node, tag});
    }
    mon_next++;
    if (!p) p = dsm_alloc(bytes, tag);                    /* más grande que un nodo: tramos en nodos contiguos */
    CHECK(p, "no hay memoria para '%s' (%.1f MiB): %s", tag, bytes / 1048576.0, dsm_strerror(dsm_errno()));
    int a = dsm_home_of(p), b = dsm_home_of((char *)p + bytes - 1);
    if (a == b) fprintf(stderr, "  %-8s %8.1f MiB en el nodo %d\n", tag, bytes / 1048576.0, a);
    else fprintf(stderr, "  %-8s %8.1f MiB repartida en los nodos %d a %d\n", tag, bytes / 1048576.0, a, b);
    return p;
}

/* Resumen de tráfico del monitor al terminar. */
static void mon_stats(void) {
    dsm_stats_t s; dsm_get_stats(&s);
    fprintf(stderr, "Monitor: fallas de lectura %lu, de escritura %lu, mejoras S->M %lu; páginas recibidas %lu, enviadas %lu; "
                    "latencia media de falla %lu us (máx %lu us)\n",
            (unsigned long)s.read_faults, (unsigned long)s.write_faults, (unsigned long)s.upgrade_faults,
            (unsigned long)s.pages_recv, (unsigned long)s.pages_sent, (unsigned long)s.fault_lat_us_avg, (unsigned long)s.fault_lat_us_max);
}
#endif
