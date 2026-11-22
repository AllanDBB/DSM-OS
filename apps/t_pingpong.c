/* t_pingpong: los dos nodos se turnan para incrementar un contador compartido: cada incremento exige
   trasladar la página (peor caso de rebote).  uso: t_pingpong conf nodo N [hold_ms] */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <sched.h>
int main(int argc, char **argv) {
    int me = atoi(argv[2]); long N = atol(argv[3]); int hold = argc > 4 ? atoi(argv[4]) : 0;
    dsm_options_t o = {.verbose = 1, .max_app_threads = 8};
    if (dsm_init(argv[1], me, &o)) return 2;
    if (dsm_wait_nodes(1, 8000)) { fprintf(stderr, "FAIL: sin par\n"); return 1; }
    volatile uint32_t *c = (volatile uint32_t *)0x200000000000ULL;
    if (me == 0) { if (dsm_alloc(4096, "pp") != (void *)c) return 1; }
    else { char t[4]; int k = 0; while (dsm_read(t, (void *)c, 4)) { if (++k > 8000) return 1; usleep(1000); } }
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    for (long i = 0; i < N; i++) {
        while ((__atomic_load_n(&c[0], __ATOMIC_ACQUIRE) & 1) != (uint32_t)me) sched_yield();   /* espera mi turno cediendo la CPU */
        __atomic_fetch_add(&c[0], 1, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&c[0], __ATOMIC_ACQUIRE) < 2 * N) sched_yield();
    clock_gettime(CLOCK_MONOTONIC, &b); double s = (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
    dsm_stats_t st; dsm_get_stats(&st); uint32_t v = __atomic_load_n(&c[0], __ATOMIC_ACQUIRE);
    fprintf(stderr, "%s nodo %d: contador=%u esperado=%ld, %.2f s, %.0f traslados/s, latencia de falla media %lu us (máx %lu us), fallas L/E/mejora %lu/%lu/%lu\n",
            v == 2 * N ? "PASS" : "FAIL", me, v, 2 * N, s, 2 * N / s, st.fault_lat_us_avg, st.fault_lat_us_max, st.read_faults, st.write_faults, st.upgrade_faults);
    usleep((me == 0 ? 1500 : 500) * 1000); if (hold) usleep(hold * 1000);
    dsm_finalize(); return v == 2 * N ? 0 : 1;
}
