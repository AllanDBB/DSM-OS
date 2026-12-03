/* sortdsm — ordenamiento paralelo (mergesort por niveles) de N enteros de 32 bits, en el modelo monitor.
 *   uso: sortdsm <conf> <nodo> [N] [hilos]        (se ejecuta solo en el monitor)
 * X y Y (N enteros cada uno) se reservan en dos nodos de memoria distintos. Fase 1: cada hilo genera y ordena
 * fragmentos de X. Fase 2: log2(C) niveles de mezcla que alternan X -> Y -> X ...; los hilos se sincronizan entre
 * niveles. Verificación: el resultado está ordenado y conserva la suma y el XOR de los datos generados. */
#include "monitor.h"
#include <pthread.h>
#include <stdint.h>

static uint64_t N, C, CH; static int T; static uint32_t *X, *Y, *cur_src, *cur_dst;
static inline uint32_t hash32(uint64_t i) { uint64_t z = i * 0x9E3779B97F4A7C15ull + 0x1234567ull; z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return (uint32_t)((z ^ (z >> 31)) >> 7); }
static int cmp(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
static int phase, level;
static void *work(void *p) {
    int g = (int)(intptr_t)p;
    if (phase == 0) {                                                     /* generar y ordenar los fragmentos g, g+T, ... */
        for (uint64_t c = g; c < C; c += T) { for (uint64_t i = c * CH; i < (c + 1) * CH; i++) X[i] = hash32(i); qsort(&X[c * CH], CH, 4, cmp); }
    } else {                                                              /* mezcla del nivel 'level' */
        uint64_t run = CH << level, jobs = C >> (level + 1);
        for (uint64_t j = g; j < jobs; j += T) {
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
    if (argc < 3) { fprintf(stderr, "uso: sortdsm <conf> <nodo> [N] [hilos]\n"); return 2; }
    N = argc > 3 ? strtoull(argv[3], 0, 0) : 20000000; T = argc > 4 ? atoi(argv[4]) : 4; if (T < 1 || T > 64) T = 4;
    mon_start(argv[1], atoi(argv[2]), T);
    C = 1; while (C < (uint64_t)T * 2) C <<= 1;                           /* fragmentos: potencia de 2, al menos 2 por hilo */
    CH = (N + C - 1) / C; N = CH * C;                                     /* N se redondea hacia arriba a múltiplo de C */
    size_t bytes = N * 4;
    fprintf(stderr, "Ordenamiento de %lu enteros con %d hilos y %lu fragmentos; datos en la memoria distribuida:\n", (unsigned long)N, T, (unsigned long)C);
    X = mon_alloc(bytes, "sort.X"); Y = mon_alloc(bytes, "sort.Y");
    double t0 = mon_now(); phase = 0; par(); double t1 = mon_now();
    phase = 1; cur_src = X; cur_dst = Y;
    for (level = 0; (CH << level) < N; level++) { par(); uint32_t *t = cur_src; cur_src = cur_dst; cur_dst = t; }   /* par() espera a todos: barrera entre niveles */
    double t2 = mon_now(); uint32_t *R = cur_src; int ok = 1;
    uint64_t sum = 0, x = 0, esum = 0, ex = 0; uint32_t prev = 0;
    for (uint64_t i = 0; i < N; i++) { uint32_t v = R[i]; if (v < prev) { ok = 0; fprintf(stderr, "FAIL: desorden en %lu (%u < %u)\n", (unsigned long)i, v, prev); break; } prev = v; sum += v; x ^= v; }
    for (uint64_t i = 0; i < N; i++) { uint32_t v = hash32(i); esum += v; ex ^= v; }
    if (sum != esum || x != ex) { ok = 0; fprintf(stderr, "FAIL: los datos no se conservaron (suma %lu vs %lu)\n", (unsigned long)sum, (unsigned long)esum); }
    fprintf(stderr, "%s sortdsm N=%lu (%.1f MiB x2) hilos=%d nodos_de_memoria=%d fragmentos=%lu  fase1 %.2f s  mezclas %.2f s  total %.2f s  (%.2f M elem/s)\n", ok ? "PASS" : "FAIL",
            (unsigned long)N, bytes / 1048576.0, T, mon_nmem, (unsigned long)C, t1 - t0, t2 - t1, t2 - t0, N / (t2 - t0) / 1e6);
    mon_stats();
    dsm_free(X); dsm_free(Y);
    dsm_finalize(); return ok ? 0 : 1;
}
