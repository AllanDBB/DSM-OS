/* t_review.c — regresión de la revisión final:
 *  (1) 200 hilos de corta vida que fallan sobre la DSM con solo 4 ranuras (las ranuras deben reciclarse);
 *  (2) 1000 candados distintos (la tabla del administrador debe liberar entradas sin uso);
 *  (3) 300 barreras seguidas con el mismo id.
 * Uso: t_review <conf> <nodo> */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL nodo %d: ", me); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
static int me; static volatile long *mine_r, *other;
static void *one(void *a) { long i = (long)a; other[i * 512] += 1; return NULL; }   /* cada hilo toca una página remota nueva: falla segura */
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "uso: %s conf nodo\n", argv[0]); return 2; }
    me = atoi(argv[2]); dsm_options_t o = {.verbose = 1, .max_app_threads = 4};
    CHECK(dsm_init(argv[1], me, &o) == 0, "init"); CHECK(dsm_wait_nodes(1, 10000) == 0, "sin par");
    mine_r = dsm_alloc(200 * 4096, me ? "rev1" : "rev0"); CHECK(mine_r, "alloc");     /* en el segmento propio */
    CHECK(dsm_barrier(1, 2) == 0, "barrera 1");
    size_t sz; other = dsm_find(me ? "rev0" : "rev1", &sz); CHECK(other && sz >= 200 * 4096, "find");
    for (long i = 0; i < 200; i++) { pthread_t t; pthread_create(&t, NULL, one, (void *)i); pthread_join(t, NULL); }
    CHECK(dsm_barrier(2, 2) == 0, "barrera 2");
    long sum = 0; for (int k = 0; k < 200; k++) sum += mine_r[k * 512] + other[k * 512];
    CHECK(sum == 400, "suma %ld (esperado 400)", sum);
    printf("PASS nodo %d: 200 hilos efímeros con 4 ranuras, suma=%ld\n", me, sum);
    for (uint32_t id = 1000; id < 2000; id++) { CHECK(dsm_lock(id) == 0, "lock %u", id); CHECK(dsm_unlock(id) == 0, "unlock %u", id); }
    printf("PASS nodo %d: 1000 candados distintos\n", me);
    for (int r = 0; r < 300; r++) CHECK(dsm_barrier(77, 2) == 0, "barrera ronda %d", r);
    printf("PASS nodo %d: 300 rondas de barrera\n", me);
    CHECK(dsm_barrier(3, 2) == 0, "barrera final");
    dsm_finalize(); return 0;
}
