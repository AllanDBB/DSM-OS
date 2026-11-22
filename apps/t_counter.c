/* t_counter: N incrementos atómicos desde cada nodo sobre la MISMA página (rebote máximo). uso: t_counter conf nodo N [hold_ms] */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
static volatile uint32_t *c; static long N;
static void *worker(void *a) { (void)a; for (long i = 0; i < N; i++) __atomic_fetch_add(&c[0], 1, __ATOMIC_SEQ_CST); return NULL; }
int main(int argc, char **argv) {
    int me = atoi(argv[2]); N = atol(argv[3]); int hold = argc > 4 ? atoi(argv[4]) : 0, T = argc > 5 ? atoi(argv[5]) : 1;
    dsm_options_t o = {.verbose = 1, .max_app_threads = 16};
    if (dsm_init(argv[1], me, &o)) return 2;
    if (dsm_wait_nodes(1, 8000)) { fprintf(stderr, "FAIL: sin par\n"); return 1; }
    c = (volatile uint32_t *)0x200000000000ULL;
    if (me == 0) { void *p = dsm_alloc(4096, "counter"); if (p != (void *)c) { fprintf(stderr, "FAIL alloc\n"); return 1; } }
    else { char t[4]; int k = 0; while (dsm_read(t, (void *)c, 4)) { if (++k > 8000) { fprintf(stderr, "FAIL esperando asignación\n"); return 1; } usleep(1000); } }
    if (me == 1) __atomic_store_n(&c[2], 1, __ATOMIC_SEQ_CST); else while (__atomic_load_n(&c[2], __ATOMIC_SEQ_CST) != 1) usleep(100);   /* arranque conjunto */
    uint64_t t0 = 0; { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); t0 = ts.tv_sec * 1000000000ULL + ts.tv_nsec; }
    pthread_t th[16]; for (int i = 0; i < T; i++) pthread_create(&th[i], NULL, worker, NULL); for (int i = 0; i < T; i++) pthread_join(th[i], NULL);
    __atomic_fetch_add(&c[1], 1, __ATOMIC_SEQ_CST);                                 /* "terminé" */
    while (__atomic_load_n(&c[1], __ATOMIC_SEQ_CST) < 2) usleep(500);
    uint32_t total = __atomic_load_n(&c[0], __ATOMIC_SEQ_CST);
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double secs = ((ts.tv_sec * 1000000000ULL + ts.tv_nsec) - t0) / 1e9;
    dsm_stats_t s; dsm_get_stats(&s);
    int ok = total == (uint32_t)(2 * N * T);
    fprintf(stderr, "%s nodo %d: contador=%u esperado=%ld  (%.2f s, %lu fallas, %lu págs recibidas)\n", ok ? "PASS" : "FAIL", me, total, 2 * N * T, secs, s.read_faults + s.write_faults + s.upgrade_faults, s.pages_recv);
    if (me == 0) usleep(1500000);
    if (hold) usleep(hold * 1000);
    dsm_finalize(); return ok ? 0 : 1;
}
