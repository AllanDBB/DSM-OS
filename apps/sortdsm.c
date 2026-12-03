/* sortdsm — ordenamiento paralelo de N enteros de 32 bits en un arreglo compartido (mergesort por niveles).
 *   uso: sortdsm conf nodo N [hilos_por_nodo]
 * Fase 1: cada trabajador (nodo x hilo) ordena sus fragmentos en sitio (X). Fase 2: log2(C) pasadas de mezcla X<->Y;
 * en cada pasada el trabajo se reparte entre nodos y las lecturas de los fragmentos vecinos cruzan la red (páginas S).
 * Verificación: el resultado está ordenado y conserva suma y XOR de los datos generados (función hash de i). */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
static int me, nn, T, W; static uint64_t N, C, CH; static uint32_t *X, *Y, *cur_src, *cur_dst;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL nodo %d (línea %d): ", me, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
#define BAR(id) do { int _e = dsm_barrier(id, nn); CHECK(_e == 0, "barrera %d: %s", id, dsm_strerror(_e)); } while (0)
static inline uint32_t hash32(uint64_t i) { uint64_t z = i * 0x9E3779B97F4A7C15ull + 0x1234567ull; z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return (uint32_t)((z ^ (z >> 31)) >> 7); }
static int cmp(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
static int phase, level;
static void *work(void *p) {
    int g = me * T + (int)(intptr_t)p;                                   /* índice global del trabajador */
    if (phase == 0) {                                                     /* generar y ordenar los fragmentos g, g+W, ... */
        for (uint64_t c = g; c < C; c += W) { for (uint64_t i = c * CH; i < (c + 1) * CH; i++) X[i] = hash32(i); qsort(&X[c * CH], CH, 4, cmp); }
    } else {                                                              /* mezcla del nivel 'level' */
        uint64_t run = CH << level, jobs = C >> (level + 1);
        for (uint64_t j = g; j < jobs; j += W) {
            uint32_t *s = cur_src + j * 2 * run, *d = cur_dst + j * 2 * run; uint64_t a = 0, b = run, ea = run, eb = 2 * run, o = 0;
            while (a < ea && b < eb) d[o++] = s[a] <= s[b] ? s[a++] : s[b++];
            while (a < ea) d[o++] = s[a++];
            while (b < eb) d[o++] = s[b++];
        }
    }
    return NULL;
}
static void par(void) { pthread_t th[64]; for (int t = 0; t < T; t++) pthread_create(&th[t], NULL, work, (void *)(intptr_t)t); for (int t = 0; t < T; t++) pthread_join(th[t], NULL); }
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "uso: sortdsm conf nodo N [hilos]\n"); return 2; }
    me = atoi(argv[2]); N = strtoull(argv[3], 0, 0); T = argc > 4 ? atoi(argv[4]) : 2; if (T < 1 || T > 64) T = 2;
    dsm_options_t o = {.verbose = 1, .max_app_threads = 128};
    CHECK(dsm_init(argv[1], me, &o) == 0, "dsm_init"); nn = dsm_node_count();
    CHECK(dsm_wait_nodes(nn - 1, 300000) == 0, "no se conectaron todos los nodos");
    W = nn * T; C = 1; while (C < (uint64_t)W) C <<= 1; if (C < 2) C = 2;
    CH = (N + C - 1) / C; N = CH * C;                                     /* N se redondea hacia arriba a múltiplo de C */
    size_t bytes = N * 4;
    if (me == 0) {
        X = dsm_alloc(bytes, "X"); Y = dsm_alloc(bytes, "Y");              /* local primero; si no cabe, el sistema reparte entre nodos */
        CHECK(X && Y, "asignación: %s", dsm_strerror(dsm_errno()));
    }
    BAR(1);
    if (me) { X = dsm_find("X", NULL); Y = dsm_find("Y", NULL); CHECK(X && Y, "dsm_find"); }
    double t0 = now(); phase = 0; par(); BAR(2); double t1 = now();
    phase = 1; cur_src = X; cur_dst = Y; int bar = 3;
    for (level = 0; (CH << level) < N; level++) { par(); BAR(bar++); uint32_t *t = cur_src; cur_src = cur_dst; cur_dst = t; }
    double t2 = now(); uint32_t *R = cur_src; int ok = 1;
    if (me == 0) {
        uint64_t sum = 0, x = 0, esum = 0, ex = 0; uint32_t prev = 0;
        for (uint64_t i = 0; i < N; i++) { uint32_t v = R[i]; if (v < prev) { ok = 0; fprintf(stderr, "FAIL: desorden en %lu (%u < %u)\n", (unsigned long)i, v, prev); break; } prev = v; sum += v; x ^= v; }
        for (uint64_t i = 0; i < N; i++) { uint32_t v = hash32(i); esum += v; ex ^= v; }
        if (sum != esum || x != ex) { ok = 0; fprintf(stderr, "FAIL: los datos no se conservaron (suma %lu vs %lu)\n", (unsigned long)sum, (unsigned long)esum); }
        fprintf(stderr, "%s sortdsm N=%lu (%.1f MiB x2) nodos=%d hilos/nodo=%d fragmentos=%lu  fase1 %.2f s  mezclas %.2f s  total %.2f s  (%.2f M elem/s)\n", ok ? "PASS" : "FAIL",
                (unsigned long)N, bytes / 1048576.0, nn, T, (unsigned long)C, t1 - t0, t2 - t1, t2 - t0, N / (t2 - t0) / 1e6);
    }
    BAR(bar++);
    dsm_stats_t s; dsm_get_stats(&s);
    fprintf(stderr, "nodo %d: fallas L/E/mejora %lu/%lu/%lu; págs recibidas %lu enviadas %lu; latencia media de falla %lu us\n", me, s.read_faults, s.write_faults, s.upgrade_faults, s.pages_recv, s.pages_sent, s.fault_lat_us_avg);
    BAR(bar++);
    if (me == 0) usleep(300000);
    dsm_finalize(); return ok ? 0 : 1;
}
