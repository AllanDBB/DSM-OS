/* mm — multiplicación de matrices C = A x B (N x N, double) sobre el DSM.
 *   uso: mm conf nodo N [hilos_por_nodo]
 * A vive en el nodo 0, B en el nodo 1 y C donde haya más espacio; cada nodo inicializa y calcula un bloque de filas.
 * Todos los nodos leen todo B (páginas compartidas S) y escriben sus filas de C (páginas M).
 * Verificación exacta: los valores son enteros pequeños, así que sum(C) = sum_k (sum_i A[i][k]) * (sum_j B[k][j]),
 * y además se recalculan 64 elementos de C con el producto punto completo. */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
static int me, nn, T; static long N; static double *A, *B, *C; static long lo, hi;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL nodo %d (línea %d): ", me, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
#define BAR(id) do { int _e = dsm_barrier(id, nn); CHECK(_e == 0, "barrera %d: %s", id, dsm_strerror(_e)); } while (0)
static inline double va(long i, long j) { return (double)((i * 3 + j) % 10); }
static inline double vb(long i, long j) { return (double)((i + j * 7) % 10); }
typedef struct { long a, b; } range_t;
static void *init_w(void *p) { range_t *r = p; for (long i = r->a; i < r->b; i++) for (long j = 0; j < N; j++) { A[i * N + j] = va(i, j); B[i * N + j] = vb(i, j); } return NULL; }
static void *mul_w(void *p) {
    range_t *r = p; double *row = malloc(N * sizeof(double));
    for (long i = r->a; i < r->b; i++) {
        memset(row, 0, N * sizeof(double));
        for (long k = 0; k < N; k++) { double aik = A[i * N + k]; const double *bk = &B[k * N]; for (long j = 0; j < N; j++) row[j] += aik * bk[j]; }
        memcpy(&C[i * N], row, N * sizeof(double));
    }
    free(row); return NULL;
}
static void par(void *(*f)(void *)) {
    pthread_t th[64]; range_t r[64]; long rows = hi - lo;
    for (int t = 0; t < T; t++) { r[t].a = lo + rows * t / T; r[t].b = lo + rows * (t + 1) / T; pthread_create(&th[t], NULL, f, &r[t]); }
    for (int t = 0; t < T; t++) pthread_join(th[t], NULL);
}
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "uso: mm conf nodo N [hilos]\n"); return 2; }
    me = atoi(argv[2]); N = atol(argv[3]); T = argc > 4 ? atoi(argv[4]) : 2; if (T < 1 || T > 64) T = 2;
    dsm_options_t o = {.verbose = 1, .max_app_threads = 128};
    CHECK(dsm_init(argv[1], me, &o) == 0, "dsm_init"); nn = dsm_node_count();
    CHECK(dsm_wait_nodes(nn - 1, 300000) == 0, "no se conectaron todos los nodos");
    size_t bytes = (size_t)N * N * sizeof(double);
    if (me == 0) {
        A = dsm_alloc_ex(bytes, &(dsm_alloc_attr_t){DSM_PLACE_NODE, 0, "A"});
        B = dsm_alloc_ex(bytes, &(dsm_alloc_attr_t){DSM_PLACE_NODE, nn > 1 ? 1 : 0, "B"});
        C = dsm_alloc_ex(bytes, &(dsm_alloc_attr_t){DSM_PLACE_MOST_FREE, -1, "C"});
        CHECK(A && B && C, "asignación de las matrices: %s", dsm_strerror(dsm_errno()));
    }
    BAR(1);
    if (me != 0) { A = dsm_find("A", NULL); B = dsm_find("B", NULL); C = dsm_find("C", NULL); CHECK(A && B && C, "dsm_find"); }
    lo = N * me / nn; hi = N * (me + 1) / nn;
    double t0 = now(); par(init_w); BAR(2); double t1 = now();
    par(mul_w); BAR(3); double t2 = now();
    int ok = 1;
    if (me == 0) {
        double sc = 0; for (long i = 0; i < N; i++) for (long j = 0; j < N; j++) sc += C[i * N + j];
        double expect = 0; for (long k = 0; k < N; k++) { double ca = 0, rb = 0; for (long i = 0; i < N; i++) ca += A[i * N + k]; for (long j = 0; j < N; j++) rb += B[k * N + j]; expect += ca * rb; }
        if (sc != expect) { ok = 0; fprintf(stderr, "FAIL: suma de C = %.0f, esperado %.0f\n", sc, expect); }
        srand(7); for (int s = 0; s < 64 && ok; s++) { long i = rand() % N, j = rand() % N; double d = 0; for (long k = 0; k < N; k++) d += va(i, k) * vb(k, j);
            if (C[i * N + j] != d) { ok = 0; fprintf(stderr, "FAIL: C[%ld][%ld] = %.0f, esperado %.0f\n", i, j, C[i * N + j], d); } }
        double ft = 2.0 * N * N * N;
        fprintf(stderr, "%s mm N=%ld nodos=%d hilos/nodo=%d  memoria DSM=%.1f MiB  init %.2f s  cálculo %.2f s (%.2f GFLOP/s)  suma(C)=%.0f\n",
                ok ? "PASS" : "FAIL", N, nn, T, 3.0 * bytes / (1 << 20), t1 - t0, t2 - t1, ft / (t2 - t1) / 1e9, sc);
    }
    BAR(4);
    dsm_stats_t s; dsm_get_stats(&s);
    fprintf(stderr, "nodo %d: filas %ld..%ld; fallas L/E/mejora %lu/%lu/%lu; págs recibidas %lu enviadas %lu; latencia media de falla %lu us\n", me, lo, hi - 1,
            s.read_faults, s.write_faults, s.upgrade_faults, s.pages_recv, s.pages_sent, s.fault_lat_us_avg);
    BAR(5);
    if (me == 0) usleep(300000);
    dsm_finalize(); return ok ? 0 : 1;
}
