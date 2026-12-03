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
#include <unistd.h>
#include <errno.h>

static int mon_me, mon_nn, mon_mem[32], mon_nmem, mon_next;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL (línea %d): ", __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)   /* sin despedirse: los nodos liberan lo que creó este proceso */
static double mon_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* Inicia un proceso de aplicación del monitor (nodos 0..app_nodes-1 de la configuración; varias apps pueden correr a
 * la vez, cada una con su número) y espera a los nodos de memoria (app_nodes..n-1): hasta 10 s a que estén todos; si
 * falta alguno, sigue con los que estén en línea (al menos uno). Los datos se reparten solo entre esos. */
static inline int mon_local_only(void) { return mon_nmem == 1 && mon_mem[0] == mon_me; }
static int mon_online(int i) { dsm_node_info_t ni; return !dsm_node_info(i, &ni) && ni.state == 2; }
static void mon_start(const char *conf, int me, int threads) {
    dsm_options_t o = {.verbose = 1, .max_app_threads = threads + 8};
    dsm_err_t e = dsm_init(conf, me, &o); CHECK(e == 0, "dsm_init: %s", dsm_strerror(e));
    mon_me = me; mon_nn = dsm_node_count(); int A = dsm_app_nodes();
    if (A >= mon_nn) A = mon_nn > 1 ? mon_nn - 1 : 0;                 /* configuraciones sin nodos de memoria explícitos */
    CHECK(me < A || mon_nn == 1, "el nodo %d es un nodo de memoria (app_nodes = %d): las aplicaciones usan los nodos 0..%d", me, A, A - 1);
    fprintf(stderr, "Monitor (nodo %d de aplicación): esperando a %d nodo(s) de memoria...\n", me, mon_nn - A);
    double end = mon_now() + 10; int on = 0;           /* nunca se queda esperando: a los 10 s sigue con lo que haya */
    for (;;) {
        on = 0; for (int i = A; i < mon_nn; i++) on += mon_online(i);
        if (on == mon_nn - A || mon_now() > end) break;
        usleep(100000);
    }
    for (int i = A; i < mon_nn; i++) {
        if (mon_online(i)) mon_mem[mon_nmem++] = i;
        else fprintf(stderr, "Monitor: AVISO: el nodo %d no está en línea; se sigue sin él\n", i);
    }
    if (!mon_nmem) {                                      /* ningún nodo de memoria: se trabaja con la memoria de este nodo */
        if (mon_nn - A > 0) fprintf(stderr, "Monitor: AVISO: ningún nodo de memoria en línea; se usa la memoria de este nodo (encienda los demás con ./lab.sh memoria)\n");
        mon_mem[mon_nmem++] = me;
    }
    if (mon_local_only()) fprintf(stderr, "Monitor: 0 nodos de memoria en línea: los datos van en la memoria de este nodo (%d)", me);
    else { fprintf(stderr, "Monitor: %d nodo(s) de memoria en línea:", mon_nmem); for (int k = 0; k < mon_nmem; k++) fprintf(stderr, " %d", mon_mem[k]); }
    for (int i = 0; i < A; i++) if (i != me && mon_online(i)) fprintf(stderr, "  (otra aplicación corre en el nodo %d)", i);
    fprintf(stderr, "\n");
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
