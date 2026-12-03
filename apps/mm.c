/* mm — multiplicación de matrices C = A x B (N x N, double) en el modelo monitor.
 *   uso: mm <conf> <nodo> [N] [hilos] [carpeta_salida]        (se ejecuta solo en el monitor)
 * Muestra la esquina superior izquierda de A, B y C (entrada y salida) y, si se da carpeta_salida, escribe ahí
 * A.txt, B.txt y C.txt completas (una fila por línea), leídas de la memoria distribuida.
 * A, B y C se reservan en tres nodos de memoria distintos (por turnos). Los hilos del monitor inicializan A y B y
 * calculan bloques de filas de C: cada página que tocan llega por la red desde su nodo hogar.
 * Verificación exacta: los valores son enteros pequeños, así que sum(C) = sum_k (sum_i A[i][k]) * (sum_j B[k][j]),
 * y además se recalculan 64 elementos de C con el producto punto completo. Al final se libera todo. */
#include "monitor.h"
#include <pthread.h>
#include <sys/stat.h>

static long N; static int T; static double *A, *B, *C;
static inline unsigned hh(unsigned long x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdUL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53UL; x ^= x >> 33; return (unsigned)x; }
static inline double va(long i, long j) { return (double)(hh((unsigned long)i * 1000003UL + j) % 10); }        /* enteros 0..9 pseudoaleatorios */
static inline double vb(long i, long j) { return (double)(hh((unsigned long)j * 999983UL + i + 77) % 10); }
typedef struct { long a, b; } range_t;
static void *init_w(void *p) { range_t *r = p; for (long i = r->a; i < r->b; i++) for (long j = 0; j < N; j++) { A[i * N + j] = va(i, j); B[i * N + j] = vb(i, j); } return NULL; }
static void *mul_w(void *p) {
    range_t *r = p; double *row = malloc(N * sizeof(double));          /* fila temporal local (no es dato compartido) */
    for (long i = r->a; i < r->b; i++) {
        memset(row, 0, N * sizeof(double));
        for (long k = 0; k < N; k++) { double aik = A[i * N + k]; const double *bk = &B[k * N]; for (long j = 0; j < N; j++) row[j] += aik * bk[j]; }
        memcpy(&C[i * N], row, N * sizeof(double));
    }
    free(row); return NULL;
}
static void par(void *(*f)(void *)) {
    pthread_t th[64]; range_t r[64];
    for (int t = 0; t < T; t++) { r[t].a = N * t / T; r[t].b = N * (t + 1) / T; pthread_create(&th[t], NULL, f, &r[t]); }
    for (int t = 0; t < T; t++) pthread_join(th[t], NULL);
}
static void show(const char *name, const double *M) {
    long k = N < 6 ? N : 6;
    printf("%s (esquina %ldx%ld de %ldx%ld):\n", name, k, k, N, N);
    for (long i = 0; i < k; i++) { printf("   "); for (long j = 0; j < k; j++) printf("%8.0f", M[i * N + j]); printf("%s\n", N > k ? "  ..." : ""); }
    if (N > k) printf("   ...\n");
}
static void dump(const char *dir, const char *name, const double *M) {
    char path[512]; snprintf(path, sizeof path, "%s/%s", dir, name); FILE *f = fopen(path, "w");
    if (!f) { fprintf(stderr, "no se pudo escribir %s: %s\n", path, strerror(errno)); return; }
    for (long i = 0; i < N; i++) { for (long j = 0; j < N; j++) fprintf(f, j ? " %.0f" : "%.0f", M[i * N + j]); fputc('\n', f); }
    fclose(f); printf("   escrito %s\n", path);
}
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "uso: mm <conf> <nodo> [N] [hilos] [carpeta_salida]\n"); return 2; }
    const char *outdir = argc > 5 ? argv[5] : NULL;
    N = argc > 3 ? atol(argv[3]) : 1024; T = argc > 4 ? atoi(argv[4]) : 4; if (T < 1 || T > 64) T = 4;
    mon_start(argv[1], atoi(argv[2]), T);
    size_t bytes = (size_t)N * N * sizeof(double);
    fprintf(stderr, "Multiplicación de matrices %ldx%ld con %d hilos; datos en la memoria distribuida:\n", N, N, T);
    A = mon_alloc(bytes, "mm.A"); B = mon_alloc(bytes, "mm.B"); C = mon_alloc(bytes, "mm.C");
    double t0 = mon_now(); par(init_w); double t1 = mon_now();
    printf("\n== ENTRADA ==\n"); show("A", A); show("B", B); fflush(stdout);
    double tm = mon_now(); par(mul_w); double t2 = mon_now(); t2 = t1 + (t2 - tm);   /* sin contar el tiempo de imprimir */
    printf("\n== SALIDA ==\n"); show("C = A x B", C);
    int ok = 1;
    double sc = 0; for (long i = 0; i < N; i++) for (long j = 0; j < N; j++) sc += C[i * N + j];
    double expect = 0; for (long k = 0; k < N; k++) { double ca = 0, rb = 0; for (long i = 0; i < N; i++) ca += A[i * N + k]; for (long j = 0; j < N; j++) rb += B[k * N + j]; expect += ca * rb; }
    if (sc != expect) { ok = 0; fprintf(stderr, "FAIL: suma de C = %.0f, esperado %.0f\n", sc, expect); }
    srand(7); for (int s = 0; s < 64 && ok; s++) { long i = rand() % N, j = rand() % N; double d = 0; for (long k = 0; k < N; k++) d += va(i, k) * vb(k, j);
        if (C[i * N + j] != d) { ok = 0; fprintf(stderr, "FAIL: C[%ld][%ld] = %.0f, esperado %.0f\n", i, j, C[i * N + j], d); }
        else if (s < 3) printf("   comprobación: C[%ld][%ld] = %.0f  y el producto punto fila %ld de A x columna %ld de B = %.0f  OK\n", i, j, C[i * N + j], i, j, d); }
    printf("   suma de todos los elementos de C = %.0f (esperada %.0f)\n", sc, expect);
    if (outdir) { mkdir(outdir, 0755); printf("Matrices completas:\n"); dump(outdir, "A.txt", A); dump(outdir, "B.txt", B); dump(outdir, "C.txt", C); }
    printf("\n"); fflush(stdout);
    double ft = 2.0 * N * N * N;
    fprintf(stderr, "%s mm N=%ld hilos=%d nodos_de_memoria=%d  memoria DSM=%.1f MiB  init %.2f s  cálculo %.2f s (%.2f GFLOP/s)  suma(C)=%.0f\n",
            ok ? "PASS" : "FAIL", N, T, mon_nmem, 3.0 * bytes / 1048576.0, t1 - t0, t2 - t1, ft / (t2 - t1) / 1e9, sc);
    mon_stats();
    dsm_free(A); dsm_free(B); dsm_free(C);
    dsm_finalize(); return ok ? 0 : 1;
}
