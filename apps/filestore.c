/* filestore — guarda un archivo grande (p. ej. un video) en la memoria distribuida y lo lee desde otros nodos.
 *   uso: filestore conf nodo archivo_entrada [archivo_salida]
 * El nodo 0 carga el archivo con dsm_write (si no cabe en su segmento, el sistema lo reparte entre nodos) y publica
 * tamaño y CRC32 en la cabecera. Los demás nodos lo localizan con dsm_find, verifican el CRC32 leyéndolo por la red y,
 * si se pide, lo escriben a disco (el script de pruebas lo compara con cmp). */
#include "dsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
static int me, nn;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL nodo %d (línea %d): ", me, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } } while (0)
#define BAR(id) do { int _e = dsm_barrier(id, nn); CHECK(_e == 0, "barrera %d: %s", id, dsm_strerror(_e)); } while (0)
static uint32_t crc32u(uint32_t crc, const uint8_t *p, size_t n) {
    static uint32_t tab[256]; static int init;
    if (!init) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; } init = 1; }
    crc = ~crc; while (n--) crc = tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8); return ~crc;
}
typedef struct { uint64_t magic, size; uint32_t crc, pad; } hdr_t;
#define BLK (1 << 20)
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "uso: filestore conf nodo entrada [salida]\n"); return 2; }
    me = atoi(argv[2]); dsm_options_t o = {.verbose = 1, .max_app_threads = 16};
    CHECK(dsm_init(argv[1], me, &o) == 0, "dsm_init"); nn = dsm_node_count(); CHECK(dsm_wait_nodes(nn - 1, 300000) == 0, "no se conectaron todos");
    uint8_t *buf = malloc(BLK); int ok = 1; double t0 = now();
    if (me == 0) {
        FILE *f = fopen(argv[3], "rb"); CHECK(f, "no se puede abrir %s", argv[3]);
        fseek(f, 0, SEEK_END); uint64_t size = ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t *m = dsm_alloc(size + sizeof(hdr_t), "archivo"); CHECK(m, "dsm_alloc(%lu): %s", (unsigned long)size, dsm_strerror(dsm_errno()));
        uint32_t crc = 0; uint64_t off = 0; size_t n;
        while ((n = fread(buf, 1, BLK, f)) > 0) { CHECK(dsm_write(m + sizeof(hdr_t) + off, buf, n) == 0, "dsm_write"); crc = crc32u(crc, buf, n); off += n; }
        fclose(f); hdr_t h = {0xF11E5707ull, size, crc, 0}; CHECK(dsm_write(m, &h, sizeof h) == 0, "dsm_write cabecera");
        fprintf(stderr, "nodo 0: archivo de %lu bytes (%.1f MiB) guardado en la DSM, crc32=%08x, %.2f s\n", (unsigned long)size, size / 1048576.0, crc, now() - t0);
    }
    BAR(1);
    if (me != 0) {
        size_t sz; uint8_t *m = dsm_find("archivo", &sz); CHECK(m, "dsm_find(archivo)");
        hdr_t h; CHECK(dsm_read(&h, m, sizeof h) == 0 && h.magic == 0xF11E5707ull, "cabecera inválida");
        FILE *out = argc > 4 ? fopen(argv[4], "wb") : NULL; uint32_t crc = 0;
        for (uint64_t off = 0; off < h.size; off += BLK) { size_t n = h.size - off < BLK ? h.size - off : BLK; CHECK(dsm_read(buf, m + sizeof(hdr_t) + off, n) == 0, "dsm_read en %lu", (unsigned long)off); crc = crc32u(crc, buf, n); if (out) fwrite(buf, 1, n, out); }
        if (out) fclose(out);
        ok = crc == h.crc; fprintf(stderr, "%s nodo %d: leyó %lu bytes por la red, crc32=%08x (esperado %08x), %.2f s (%.1f MiB/s)\n", ok ? "PASS" : "FAIL", me, (unsigned long)h.size, crc, h.crc, now() - t0, h.size / 1048576.0 / (now() - t0));
    }
    BAR(2);
    dsm_stats_t s; dsm_get_stats(&s);
    fprintf(stderr, "nodo %d: págs recibidas %lu enviadas %lu; fallas %lu\n", me, s.pages_recv, s.pages_sent, s.read_faults + s.write_faults + s.upgrade_faults);
    BAR(3); if (me == 0) usleep(300000);
    dsm_finalize(); return ok ? 0 : 1;
}
