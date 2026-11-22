/* t_e3: funciones del Prototipo 2 con dos nodos.  uso: t_e3 conf nodo
 * 1) candado global + barrera  2) dsm_find / dsm_free / reasignación en cero
 * 3) asignación que cruza segmentos  4) devolución de páginas al salir un nodo (writeback) */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#define PG 4096
static int me;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL nodo %d (línea %d): ", me, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
#define BAR(id) CHECK(dsm_barrier(id, 2) == 0, "barrera %d", id)
static volatile uint64_t *ctr;
static void *lw(void *a) { (void)a; for (int i = 0; i < 2000; i++) { CHECK(dsm_lock(5) == 0, "lock"); *ctr = *ctr + 1; CHECK(dsm_unlock(5) == 0, "unlock"); } return NULL; }
int main(int argc, char **argv) {
    me = atoi(argv[2]); dsm_options_t o = {.verbose = 1, .max_app_threads = 16};
    CHECK(dsm_init(argv[1], me, &o) == 0, "dsm_init");
    CHECK(dsm_wait_nodes(1, 8000) == 0, "sin par");
    size_t sz = 0;

    /* ---- 1. candado + barrera: lectura-modificación-escritura NO atómica protegida por el candado ---- */
    if (me == 0) { ctr = dsm_alloc(PG, "contador"); CHECK(ctr, "alloc contador: %s", dsm_strerror(dsm_errno())); }
    BAR(1);
    if (me == 1) { ctr = dsm_find("contador", &sz); CHECK(ctr && sz == PG, "dsm_find(contador)"); }
    pthread_t t[2]; for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, lw, NULL); for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    BAR(2);
    CHECK(*ctr == 8000, "contador con candado = %lu (esperado 8000)", (unsigned long)*ctr);
    fprintf(stderr, "nodo %d: candado global y barrera OK (contador=%lu)\n", me, (unsigned long)*ctr);
    BAR(3);

    /* ---- 2. dsm_find / dsm_free ---- */
    if (me == 1) { volatile uint32_t *p = dsm_alloc_ex(3 * PG, &(dsm_alloc_attr_t){DSM_PLACE_NODE, 1, "temporal"}); CHECK(p, "alloc temporal"); for (int i = 0; i < 3 * PG / 4; i++) p[i] = 0xC0DE0000u + i; }
    BAR(4);
    volatile uint32_t *tp = NULL;
    if (me == 0) { tp = dsm_find("temporal", &sz); CHECK(tp && sz == 3 * PG, "dsm_find(temporal)"); CHECK(tp[5] == 0xC0DE0005u && tp[3 * PG / 4 - 1] == 0xC0DE0000u + 3 * PG / 4 - 1, "contenido de 'temporal'"); }
    BAR(5);
    if (me == 0) { CHECK(dsm_free((void *)tp) == 0, "dsm_free: %s", dsm_strerror(dsm_errno())); CHECK(dsm_find("temporal", NULL) == NULL, "'temporal' sigue encontrándose tras liberar"); }
    BAR(6);
    if (me == 1) {
        char b[4]; int e = dsm_read(b, (void *)(0x200000000000ULL + 2048ull * PG), 4);
        CHECK(e == DSM_E_NOT_ALLOC, "leer página liberada devolvió %d (%s)", e, dsm_strerror(e));
        volatile uint32_t *q = dsm_alloc_ex(PG, &(dsm_alloc_attr_t){DSM_PLACE_NODE, 1, "reuso"}); CHECK(q == (volatile uint32_t *)(0x200000000000ULL + 2048ull * PG), "no reutilizó el hueco (%p)", (void *)q);
        CHECK(q[1] == 0 && q[7] == 0, "la página reasignada no está en cero (%x)", q[1]);
        CHECK(dsm_free((void *)q) == 0, "dsm_free(reuso)");
    }
    fprintf(stderr, "nodo %d: dsm_find/dsm_free OK\n", me);
    BAR(7);

    /* ---- 3. asignación mayor que un segmento: cola del nodo 0 + cabeza del nodo 1 ---- */
    enum { BIG = 3000 };
    volatile uint32_t *big = NULL;
    if (me == 0) {
        big = dsm_alloc((size_t)BIG * PG, "grande"); CHECK(big, "alloc grande: %s", dsm_strerror(dsm_errno()));
        for (int p = 0; p < BIG; p++) { big[p * PG / 4] = 0x10000000u + p; big[p * PG / 4 + PG / 4 - 1] = 0x20000000u + p; }
    }
    BAR(8);
    if (me == 1) {
        big = dsm_find("grande", &sz); CHECK(big && sz == (size_t)BIG * PG, "dsm_find(grande) sz=%zu", sz);
        for (int p = 0; p < BIG; p++) CHECK(big[p * PG / 4] == 0x10000000u + p && big[p * PG / 4 + PG / 4 - 1] == 0x20000000u + p, "página %d de la asignación grande", p);
        for (int p = 0; p < BIG; p += 7) big[p * PG / 4 + 1] = 0x30000000u + p;                 /* escribe en ambos tramos */
    }
    BAR(9);
    if (me == 0) { big = dsm_find("grande", &sz); for (int p = 0; p < BIG; p += 7) CHECK(big[p * PG / 4 + 1] == 0x30000000u + p, "escritura remota en página %d", p); }
    BAR(10);
    if (me == 1) CHECK(dsm_free((void *)big) == 0, "dsm_free(grande): %s", dsm_strerror(dsm_errno()));
    BAR(11);
    if (me == 0) {                                   /* las páginas libres del otro nodo llegan por heartbeat: se espera a que se actualicen */
        dsm_node_info_t ni, n1; int tries = 0;
        do { usleep(100000); dsm_node_info(0, &ni); dsm_node_info(1, &n1); } while (ni.free_pages + n1.free_pages < 2 * 2048 - 1 && ++tries < 40);
        CHECK(ni.free_pages + n1.free_pages >= 2 * 2048 - 1, "páginas libres tras liberar: %u + %u", ni.free_pages, n1.free_pages); }
    fprintf(stderr, "nodo %d: asignación que cruza segmentos OK (%d págs)\n", me, BIG);
    BAR(12);

    /* ---- 4. writeback al salir ---- */
    volatile uint32_t *wb = NULL;
    if (me == 0) { wb = dsm_alloc(PG, "wb"); CHECK(wb, "alloc wb"); }
    BAR(13);
    if (me == 1) {
        wb = dsm_find("wb", NULL); CHECK(wb, "find wb"); wb[0] = 0xFEEDBEEFu; wb[PG / 4 - 1] = 0xABCD1234u;
        dsm_stats_t s; dsm_get_stats(&s); CHECK(s.pages_M >= 1, "esperaba una página M");
        fprintf(stderr, "nodo 1: sale con una página M ajena; dsm_finalize debe devolverla\n");
        dsm_finalize(); fprintf(stderr, "PASS nodo 1\n"); return 0;
    }
    int w = 0; dsm_node_info_t ni; do { usleep(50000); dsm_node_info(1, &ni); } while (ni.state == ND_ONLINE && ++w < 200);
    CHECK(ni.state != ND_ONLINE, "el nodo 1 no salió");
    CHECK(wb[0] == 0xFEEDBEEFu && wb[PG / 4 - 1] == 0xABCD1234u, "la página devuelta al salir el nodo 1 se perdió (%x)", wb[0]);
    fprintf(stderr, "nodo 0: writeback al salir OK\n");
    dsm_stats_t s; dsm_get_stats(&s);
    fprintf(stderr, "PASS nodo 0  (fallas %lu, págs recibidas %lu, tiempos agotados %lu)\n", s.read_faults + s.write_faults + s.upgrade_faults, s.pages_recv, s.timeouts);
    dsm_finalize(); return 0;
}
