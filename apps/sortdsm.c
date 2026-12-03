/* sortdsm — ordenamiento paralelo (mergesort por niveles) de enteros de 64 bits, en el modelo monitor.
 *   uso: sortdsm <conf> <nodo> [N | archivo_de_numeros] [hilos] [archivo_salida]     (se ejecuta en el monitor)
 * Entrada: N números generados, o un archivo de texto con números enteros (separados por espacios o líneas; p. ej.
 * los tamaños reales de los archivos del disco: ./lab.sh datos). X y Y se reservan en dos nodos de memoria distintos.
 * Fase 1: cada hilo ordena fragmentos de X. Fase 2: log2(C) niveles de mezcla que alternan X -> Y -> X ...; los hilos
 * se sincronizan entre niveles. Muestra el inicio de la entrada y el inicio y el final de la salida; con
 * archivo_salida escribe ahí todos los números ordenados. Verificación: orden, y misma suma y XOR que la entrada. */
#include "monitor.h"
#include <pthread.h>
#include <stdint.h>
#include <ctype.h>

static uint64_t N, NR, C, CH; static int T, from_file; static int64_t *X, *Y, *cur_src, *cur_dst;
static inline int64_t gen(uint64_t i) { uint64_t z = i * 0x9E3779B97F4A7C15ull + 0x1234567ull; z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return (int64_t)((z ^ (z >> 31)) % 1000000000ull); }
static int cmp(const void *a, const void *b) { int64_t x = *(const int64_t *)a, y = *(const int64_t *)b; return x < y ? -1 : x > y; }
static int phase, level;
static void *work(void *p) {
    int g = (int)(intptr_t)p;
    if (phase == 0) {                                                     /* (generar y) ordenar los fragmentos g, g+T, ... */
        for (uint64_t c = g; c < C; c += T) {
            if (!from_file) for (uint64_t i = c * CH; i < (c + 1) * CH; i++) X[i] = gen(i);
            qsort(&X[c * CH], CH, sizeof(int64_t), cmp);
        }
    } else {                                                              /* mezcla del nivel 'level' */
        uint64_t run = CH << level, jobs = C >> (level + 1);
        for (uint64_t j = g; j < jobs; j += T) {
            int64_t *s = cur_src + j * 2 * run, *d = cur_dst + j * 2 * run; uint64_t a = 0, b = run, ea = run, eb = 2 * run, o = 0;
            while (a < ea && b < eb) d[o++] = s[a] <= s[b] ? s[a++] : s[b++];
            while (a < ea) d[o++] = s[a++];
            while (b < eb) d[o++] = s[b++];
        }
    }
    return NULL;
}
static void par(void) { pthread_t th[64]; for (int t = 0; t < T; t++) pthread_create(&th[t], NULL, work, (void *)(intptr_t)t); for (int t = 0; t < T; t++) pthread_join(th[t], NULL); }
/* lee el siguiente entero del archivo; 0 al final */
static int next_num(FILE *f, int64_t *v) {
    int ch;
    for (;;) {
        while ((ch = fgetc(f)) != EOF && !(isdigit(ch) || ch == '-')) ;
        if (ch == EOF) return 0;
        int neg = ch == '-'; int64_t x = 0; int dig = 0;
        if (neg) ch = fgetc(f);
        while (ch != EOF && isdigit(ch)) { x = x * 10 + (ch - '0'); dig = 1; ch = fgetc(f); }
        if (dig) { *v = neg ? -x : x; return 1; }
    }
}
static void show(const char *what, const int64_t *a, uint64_t n, int tail) {
    printf("%s", what);
    uint64_t k = n < 10 ? n : 10;
    for (uint64_t i = 0; i < k; i++) printf(" %lld", (long long)a[i]);
    if (tail && n > 20) { printf("  ...  "); for (uint64_t i = n - 10; i < n; i++) printf(" %lld", (long long)a[i]); }
    else if (n > k) printf("  ...");
    printf("\n");
}
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "uso: sortdsm <conf> <nodo> [N | archivo_de_numeros] [hilos] [archivo_salida]\n"); return 2; }
    const char *in = argc > 3 ? argv[3] : "20000000", *out = argc > 5 ? argv[5] : NULL;
    T = argc > 4 ? atoi(argv[4]) : 4; if (T < 1 || T > 64) T = 4;
    FILE *fin = NULL; char *endp; strtoull(in, &endp, 0);
    if (*endp) { fin = fopen(in, "r"); CHECK(fin, "no se puede abrir %s: %s", in, strerror(errno)); from_file = 1;
        int64_t v; NR = 0; while (next_num(fin, &v)) NR++; CHECK(NR > 0, "%s no tiene números", in); rewind(fin); }
    else NR = strtoull(in, 0, 0);
    mon_start(argv[1], atoi(argv[2]), T);
    C = 1; while (C < (uint64_t)T * 2) C <<= 1;                           /* fragmentos: potencia de 2, al menos 2 por hilo */
    CH = (NR + C - 1) / C; N = CH * C;                                    /* se rellena hasta múltiplo de C */
    if (!from_file) NR = N;
    size_t bytes = N * sizeof(int64_t);
    fprintf(stderr, "Ordenamiento de %lu enteros (%s) con %d hilos y %lu fragmentos; datos en la memoria distribuida:\n",
            (unsigned long)NR, from_file ? in : "generados", T, (unsigned long)C);
    X = mon_alloc(bytes, "sort.X"); Y = mon_alloc(bytes, "sort.Y");
    uint64_t esum = 0, ex = 0;
    if (from_file) {                                                      /* carga: el hilo principal escribe X en la DSM */
        double l0 = mon_now(); int64_t v; uint64_t i = 0;
        while (i < NR && next_num(fin, &v)) { X[i++] = v; esum += (uint64_t)v; ex ^= (uint64_t)v; }
        for (; i < N; i++) X[i] = INT64_MAX;                              /* relleno: queda al final y no se muestra */
        fclose(fin); fprintf(stderr, "  entrada cargada en la DSM en %.2f s\n", mon_now() - l0);
        printf("\n== ENTRADA (%lu números de %s) ==\n", (unsigned long)NR, in); show("  primeros:", X, NR, 0);
    } else {
        int64_t first[10]; for (int i = 0; i < 10 && (uint64_t)i < N; i++) first[i] = gen(i);
        for (uint64_t i = 0; i < N; i++) { uint64_t v = (uint64_t)gen(i); esum += v; ex ^= v; }
        printf("\n== ENTRADA (%lu números pseudoaleatorios entre 0 y 999 999 999) ==\n", (unsigned long)N); show("  primeros:", first, N < 10 ? N : 10, 0);
    }
    fflush(stdout);
    double t0 = mon_now(); phase = 0; par(); double t1 = mon_now();
    phase = 1; cur_src = X; cur_dst = Y;
    for (level = 0; (CH << level) < N; level++) { par(); int64_t *t = cur_src; cur_src = cur_dst; cur_dst = t; }   /* par() espera a todos: barrera entre niveles */
    double t2 = mon_now(); int64_t *R = cur_src; int ok = 1;
    uint64_t sum = 0, x = 0; int64_t prev = INT64_MIN;
    for (uint64_t i = 0; i < NR; i++) { int64_t v = R[i]; if (v < prev) { ok = 0; fprintf(stderr, "FAIL: desorden en %lu (%lld < %lld)\n", (unsigned long)i, (long long)v, (long long)prev); break; } prev = v; sum += (uint64_t)v; x ^= (uint64_t)v; }
    if (sum != esum || x != ex) { ok = 0; fprintf(stderr, "FAIL: los datos no se conservaron (suma %lu vs %lu)\n", (unsigned long)sum, (unsigned long)esum); }
    printf("\n== SALIDA (ordenada) ==\n"); show("  ", R, NR, 1);
    printf("  mínimo %lld   máximo %lld   mediana %lld\n", (long long)R[0], (long long)R[NR - 1], (long long)R[NR / 2]);
    printf("  suma y XOR iguales a los de la entrada: %s\n", sum == esum && x == ex ? "sí" : "NO");
    if (out) { FILE *f = fopen(out, "w"); if (!f) fprintf(stderr, "no se pudo escribir %s: %s\n", out, strerror(errno));
        else { for (uint64_t i = 0; i < NR; i++) fprintf(f, "%lld\n", (long long)R[i]); fclose(f); printf("  escrito %s (%lu líneas, leídas de la memoria distribuida)\n", out, (unsigned long)NR); } }
    printf("\n"); fflush(stdout);
    fprintf(stderr, "%s sortdsm N=%lu (%.1f MiB x2) hilos=%d nodos_de_memoria=%d fragmentos=%lu  ordenar fragmentos %.2f s  mezclas %.2f s  total %.2f s  (%.2f M elem/s)\n", ok ? "PASS" : "FAIL",
            (unsigned long)NR, bytes / 1048576.0, T, mon_nmem, (unsigned long)C, t1 - t0, t2 - t1, t2 - t0, NR / (t2 - t0) / 1e6);
    mon_stats();
    dsm_free(X); dsm_free(Y);
    dsm_finalize(); return ok ? 0 : 1;
}
