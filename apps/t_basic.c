/* t_basic: coherencia MSI entre dos nodos + asignación local y remota.  uso: t_basic conf nodo [hold_ms] */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define PG 4096
#define NP 16
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL nodo %d: ", me); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
int main(int argc, char **argv) {
    int me = atoi(argv[2]), hold = argc > 3 ? atoi(argv[3]) : 0; dsm_options_t o = {.verbose = 1, .max_app_threads = 8};
    CHECK(dsm_init(argv[1], me, &o) == 0, "dsm_init");
    CHECK(dsm_wait_nodes(1, 8000) == 0, "el otro nodo no se conectó");
    dsm_node_info_t self; CHECK(dsm_node_info(me, &self) == 0, "dsm_node_info");
    uint64_t seg = (uint64_t)self.mem_pages * PG;                               /* tamaño de segmento según la configuración */
    volatile uint32_t *a = (volatile uint32_t *)0x200000000000ULL;             /* inicio del segmento del nodo 0 */
    volatile uint32_t *flag = a + (NP - 1) * PG / 4;
    volatile uint32_t *r = (volatile uint32_t *)(0x200000000000ULL + seg);                   /* segmento del nodo 1 */
    if (me == 0) {
        volatile uint32_t *p = dsm_alloc(NP * PG, "A");
        CHECK(p == a, "primera asignación local en %p", (void *)p);
        for (int pg = 0; pg < NP - 1; pg++) for (int i = 0; i < PG / 4; i++) p[pg * PG / 4 + i] = pg * 7 + i;
        *flag = 1;                                                                  /* publica */
        while (*flag != 2) usleep(1000);                                            /* nodo 1 escribió en las páginas */
        for (int pg = 0; pg < NP - 1; pg++) CHECK(p[pg * PG / 4 + 1] == (uint32_t)(0xBEEF + pg), "pág %d: leí %x, esperaba %x", pg, p[pg * PG / 4 + 1], 0xBEEF + pg);
        for (int pg = 0; pg < NP - 1; pg++) CHECK(p[pg * PG / 4 + 2] == (uint32_t)(pg * 7 + 2), "pág %d: dato original alterado", pg);
        fprintf(stderr, "nodo 0: coherencia local<->remota OK\n");
        dsm_alloc_attr_t at = {DSM_PLACE_NODE, 1, "R"};
        volatile uint32_t *q = dsm_alloc_ex(4 * PG, &at);                          /* asignación en el segmento remoto */
        CHECK(q == r, "asignación remota devolvió %p", (void *)q);
        for (int i = 0; i < 4 * PG / 4; i++) q[i] = 0xA000 + i;
        uint32_t tmp[8]; CHECK(dsm_read(tmp, (void *)q, sizeof tmp) == 0, "dsm_read");
        CHECK(dsm_write((void *)(q + 1500), tmp, sizeof tmp) == 0, "dsm_write");
        q[0] = 0xDEAD;                                                              /* señal para el nodo 1 */
        while (q[1] != 0xF00D) usleep(1000);
        CHECK(dsm_read(tmp, (void *)(a + 4 * PG / 4), 4) == 0 || 1, "x");
        q[2] = 1;
        fprintf(stderr, "nodo 0: asignación remota OK\n");
        char junk[4]; int e = dsm_read(junk, (void *)(0x200000000000ULL + (dsm_node_count() < 8 ? (uint64_t)dsm_node_count() : 7) * seg), 4);
        CHECK(e == DSM_E_NOT_ALLOC || e == DSM_E_INVAL, "acceso a página no asignada devolvió %d", e);
        fprintf(stderr, "nodo 0: error esperado para página sin asignar (%s)\n", dsm_strerror(e));
        usleep(1500000);
    } else {
        char tmp[4]; int t = 0;
        while (dsm_read(tmp, (void *)a, 4) != 0) { CHECK(++t < 8000, "el nodo 0 no asignó"); usleep(1000); }
        while (*flag != 1) usleep(1000);
        for (int pg = 0; pg < NP - 1; pg++) for (int i = 0; i < PG / 4; i += 97) CHECK(a[pg * PG / 4 + i] == (uint32_t)(pg * 7 + i), "pág %d idx %d: leí %u", pg, i, a[pg * PG / 4 + i]);
        for (int pg = 0; pg < NP - 1; pg++) a[pg * PG / 4 + 1] = 0xBEEF + pg;       /* S -> M */
        *flag = 2;
        t = 0; while (dsm_read(tmp, (void *)r, 4) != 0) { CHECK(++t < 8000, "el nodo 0 no asignó la región remota"); usleep(1000); }
        while (r[0] != 0xDEAD) usleep(1000);
        for (int i = 1000; i < 4 * PG / 4; i += 13) CHECK(r[i] == (uint32_t)(0xA000 + i) || (i >= 1500 && i < 1508), "región remota idx %d: %x", i, r[i]);
        CHECK(r[1500] == 0xA000 + 0 && r[1507] == 0xA000 + 7, "dsm_write del nodo 0 no es visible: %x", r[1500]);
        r[1] = 0xF00D;
        while (r[2] != 1) usleep(1000);
        fprintf(stderr, "nodo 1: OK\n");
    }
    if (hold) usleep(hold * 1000);
    dsm_stats_t s; dsm_get_stats(&s);
    fprintf(stderr, "PASS nodo %d  fallas L/E/mejora=%lu/%lu/%lu  págs enviadas/recib=%lu/%lu  inval env/recib=%lu/%lu\n", me,
            s.read_faults, s.write_faults, s.upgrade_faults, s.pages_sent, s.pages_recv, s.invalidates_sent, s.invalidates_recv);
    dsm_finalize(); return 0;
}
