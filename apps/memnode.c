/* memnode — nodo de memoria del DSM.
 *
 *   memnode <conf> <nodo>
 *
 * Se arranca una vez en cada computadora que solo aporta memoria. Queda encendido: es el hogar de las páginas de su
 * segmento, responde las peticiones de páginas, asignación, candados y barreras de los demás nodos y atiende las
 * consultas (dsmctl / página web). No ejecuta ninguna aplicación: las aplicaciones corren en el monitor y usan esta
 * memoria por la red. Cada 5 s muestra su estado. Ctrl+C: devuelve lo pendiente, se despide (GOODBYE) y sale. */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>

static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "uso: %s <conf> <nodo>\n", argv[0]); return 2; }
    int me = atoi(argv[2]);
    dsm_options_t o = {.verbose = 1, .max_app_threads = 8};
    dsm_err_t e = dsm_init(argv[1], me, &o);
    if (e) { fprintf(stderr, "memnode: dsm_init: %s\n", dsm_strerror(e)); return 1; }
    struct sigaction sa = {.sa_handler = on_sig}; sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL);
    int n = dsm_node_count();
    dsm_node_info_t self; dsm_node_info(me, &self);
    printf("Nodo de memoria %d listo: aporta %u páginas (%.0f MiB). Esperando al monitor y a los demás nodos.\n"
           "Ctrl+C para apagarlo.\n", me, self.mem_pages, self.mem_pages * 4096.0 / 1048576.0);
    fflush(stdout);
    uint64_t last_sent = 0, last_recv = 0;
    while (!stop) {
        for (int i = 0; i < 50 && !stop; i++) usleep(100000);
        if (stop) break;
        dsm_stats_t st; dsm_get_stats(&st);
        int online = 0; for (int i = 0; i < n; i++) { dsm_node_info_t ni; if (i != me && !dsm_node_info(i, &ni) && ni.state == 2) online++; }
        printf("[nodo %d] %d/%d nodos en línea | segmento: %u asignadas, %u libres | páginas servidas %llu (+%llu), recibidas %llu (+%llu)\n",
               me, online, n - 1, st.pages_home_alloc, st.pages_home_free,
               (unsigned long long)st.pages_sent, (unsigned long long)(st.pages_sent - last_sent),
               (unsigned long long)st.pages_recv, (unsigned long long)(st.pages_recv - last_recv));
        fflush(stdout);
        last_sent = st.pages_sent; last_recv = st.pages_recv;
    }
    printf("\nApagando el nodo de memoria %d...\n", me); fflush(stdout);
    dsm_finalize();
    return 0;
}
