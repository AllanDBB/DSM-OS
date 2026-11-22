/* t_fail: comportamiento ante la caída (kill -9) de un nodo que tiene páginas M y un candado.  uso: t_fail conf nodo
 * El nodo 1 imprime "READY" cuando ya modificó una página y tomó el candado 6; la prueba le envía SIGKILL. */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define PG 4096
static int me;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL nodo %d (línea %d): ", me, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
int main(int argc, char **argv) {
    me = atoi(argv[2]); dsm_options_t o = {.verbose = 1, .max_app_threads = 8};
    CHECK(dsm_init(argv[1], me, &o) == 0, "dsm_init"); CHECK(dsm_wait_nodes(1, 8000) == 0, "sin par");
    if (me == 0) { volatile uint32_t *r = dsm_alloc(2 * PG, "R"); CHECK(r, "alloc R"); r[0] = 11; r[PG / 4] = 22; }
    CHECK(dsm_barrier(1, 2) == 0, "barrera");
    if (me == 1) {
        volatile uint32_t *r = dsm_find("R", NULL); CHECK(r, "find R");
        r[0] = 1111;                                           /* la página 0 pasa a M en el nodo 1 */
        CHECK(dsm_lock(6) == 0, "lock 6");                      /* el administrador de este candado es el nodo 0 */
        fprintf(stderr, "READY\n"); sleep(60); return 0;
    }
    volatile uint32_t *r = dsm_find("R", NULL); CHECK(r, "find R");
    dsm_node_info_t ni; int w = 0;
    do { usleep(100000); dsm_node_info(1, &ni); } while (ni.state != ND_DOWN && ++w < 200);
    CHECK(ni.state == ND_DOWN, "el nodo 1 no pasó a DOWN");
    fprintf(stderr, "nodo 0: el nodo 1 está DOWN; probando la recuperación\n");
    uint32_t v; int e = dsm_read(&v, (void *)&r[0], 4);
    CHECK(e == DSM_E_LOST, "leer la página que el nodo 1 tenía en M devolvió %d (%s), esperaba 'página perdida'", e, dsm_strerror(e));
    fprintf(stderr, "nodo 0: página modificada en el nodo caído marcada como perdida (%s)\n", dsm_strerror(e));
    CHECK(dsm_read(&v, (void *)&r[PG / 4], 4) == 0 && v == 22, "la otra página debía seguir disponible (v=%u)", v);
    CHECK(dsm_lock(6) == 0, "el candado que tenía el nodo caído debía liberarse");
    CHECK(dsm_unlock(6) == 0, "unlock");
    fprintf(stderr, "nodo 0: candado del nodo caído liberado; páginas no afectadas intactas\n");
    int e2 = dsm_barrier(9, 2);                                   /* un participante no existe: no puede completarse */
    CHECK(e2 != 0, "una barrera con un nodo caído no debe completarse");
    fprintf(stderr, "PASS nodo 0 (barrera con nodo caído: %s)\n", dsm_strerror(e2));
    dsm_finalize(); return 0;
}
