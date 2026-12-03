/* filestore — guarda un archivo grande (p. ej. un video) en la memoria distribuida, en el modelo monitor.
 *
 *   filestore <conf> <nodo> guardar <archivo> [nombre]   copia el archivo a la DSM, repartido en los nodos de memoria
 *   filestore <conf> <nodo> leer    <nombre> [salida]   lo lee de vuelta por la red, verifica el CRC32 y lo escribe
 *   filestore <conf> <nodo> borrar  <nombre>            libera su memoria en los nodos
 *   (lo que hay guardado se ve con: dsmctl -c <conf> panel)
 *
 * El archivo se parte en bloques de 16 MiB; cada bloque es una asignación propia en el siguiente nodo de memoria
 * (por turnos), y un índice guarda tamaño, CRC32 y número de bloques. Al terminar 'guardar', el monitor devuelve las
 * páginas a sus nodos hogar (PAGE_WRITEBACK), así que el archivo sigue en la memoria distribuida aunque el programa
 * termine; 'leer' lo trae otra vez por la red en una ejecución posterior. */
#include "monitor.h"
#include <stdint.h>

#define BLKBYTES (16u << 20)
#define IOBUF    (1u << 20)
#define MAGIC    0xF11E5707ull
typedef struct { uint64_t magic, size; uint32_t crc, nblk, blkbytes, pad; char name[16]; } index_t;

static uint32_t crc32u(uint32_t crc, const uint8_t *p, size_t n) {
    static uint32_t tab[256]; static int init;
    if (!init) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; } init = 1; }
    crc = ~crc; while (n--) crc = tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8); return ~crc;
}
static void tag_index(char *t, const char *name) { snprintf(t, DSM_TAG_LEN, "f:%.12s", name); }
static void tag_block(char *t, const char *name, uint32_t i) { snprintf(t, DSM_TAG_LEN, "f:%.12s.%hu", name, (unsigned short)i); }   /* nombre: 12 caracteres significativos */
static const char *base_name(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }

static const char *ftype(const uint8_t *b, size_t n) {
    if (n >= 8 && !memcmp(b + 4, "ftyp", 4)) return "video MP4/MOV";
    if (n >= 4 && !memcmp(b, "\x1a\x45\xdf\xa3", 4)) return "video MKV/WebM";
    if (n >= 4 && !memcmp(b, "RIFF", 4)) return "AVI/WAV";
    if (n >= 3 && !memcmp(b, "\xff\xd8\xff", 3)) return "imagen JPEG";
    if (n >= 4 && !memcmp(b, "\x89PNG", 4)) return "imagen PNG";
    if (n >= 4 && !memcmp(b, "%PDF", 4)) return "documento PDF";
    if (n >= 2 && !memcmp(b, "PK", 2)) return "ZIP/DOCX";
    if (n >= 2 && b[0] == 0x1f && b[1] == 0x8b) return "comprimido gzip";
    if (n >= 3 && !memcmp(b, "ID3", 3)) return "audio MP3";
    for (size_t i = 0; i < n; i++) if (b[i] < 9 || (b[i] > 13 && b[i] < 32)) return "binario";
    return "texto";
}
static void hexline(const char *what, const uint8_t *b, size_t n) {
    printf("%s", what); for (size_t i = 0; i < n && i < 16; i++) printf(" %02x", b[i]); printf("\n");
}
static int guardar(const char *path, const char *name) {
    FILE *f = fopen(path, "rb"); CHECK(f, "no se puede abrir %s", path);
    fseek(f, 0, SEEK_END); uint64_t size = ftell(f); fseek(f, 0, SEEK_SET);
    char t[DSM_TAG_LEN]; tag_index(t, name);
    CHECK(!dsm_find(t, NULL), "ya hay un archivo llamado '%s' en la DSM (bórrelo primero: borrar %s)", name, name);
    uint32_t nblk = (uint32_t)((size + BLKBYTES - 1) / BLKBYTES); if (!nblk) nblk = 1;
    fprintf(stderr, "Guardando '%s' (%.1f MiB) en %u bloque(s):\n", name, size / 1048576.0, nblk);
    index_t *ix = mon_alloc(sizeof(index_t), t);
    uint8_t *buf = malloc(IOBUF); uint32_t crc = 0; double t0 = mon_now();
    { size_t n = fread(buf, 1, 16, f); fseek(f, 0, SEEK_SET);
      printf("\n== ENTRADA ==\n  archivo %s: %lu bytes (%.1f MiB), tipo %s\n", path, (unsigned long)size, size / 1048576.0, ftype(buf, n));
      hexline("  primeros bytes:", buf, n); fflush(stdout); }
    for (uint32_t b = 0; b < nblk; b++) {
        uint64_t off0 = (uint64_t)b * BLKBYTES, len = size - off0 < BLKBYTES ? size - off0 : BLKBYTES;
        tag_block(t, name, b); uint8_t *m = mon_alloc(len ? len : 1, t);
        for (uint64_t o = 0; o < len; o += IOBUF) {
            size_t n = len - o < IOBUF ? len - o : IOBUF;
            CHECK(fread(buf, 1, n, f) == n, "lectura de %s", path);
            dsm_err_t e = dsm_write(m + o, buf, n); CHECK(e == 0, "dsm_write: %s", dsm_strerror(e));
            crc = crc32u(crc, buf, n);
        }
    }
    fclose(f); free(buf);
    index_t h = {MAGIC, size, crc, nblk, BLKBYTES, 0, {0}}; strncpy(h.name, name, sizeof h.name - 1);
    CHECK(dsm_write(ix, &h, sizeof h) == 0, "dsm_write índice");
    double dt = mon_now() - t0;
    fprintf(stderr, "PASS guardado '%s': %lu bytes, crc32=%08x, %.2f s (%.1f MiB/s). Queda en los nodos de memoria hasta 'borrar'.\n",
            name, (unsigned long)size, crc, dt, size / 1048576.0 / dt);
    return 0;
}
static int leer(const char *name, const char *out_path) {
    char t[DSM_TAG_LEN]; tag_index(t, name);
    index_t *ix = dsm_find(t, NULL); CHECK(ix, "no hay ningún archivo '%s' en la DSM", name);
    index_t h; CHECK(dsm_read(&h, ix, sizeof h) == 0 && h.magic == MAGIC, "índice inválido");
    fprintf(stderr, "Leyendo '%s' (%.1f MiB, %u bloque(s)) desde los nodos de memoria:\n", name, h.size / 1048576.0, h.nblk);
    FILE *out = out_path ? fopen(out_path, "wb") : NULL; CHECK(!out_path || out, "no se puede crear %s", out_path);
    uint8_t *buf = malloc(IOBUF), first[16]; size_t nfirst = 0; uint32_t crc = 0; double t0 = mon_now();
    for (uint32_t b = 0; b < h.nblk; b++) {
        uint64_t off0 = (uint64_t)b * h.blkbytes, len = h.size - off0 < h.blkbytes ? h.size - off0 : h.blkbytes;
        tag_block(t, name, b); uint8_t *m = dsm_find(t, NULL); CHECK(m, "falta el bloque %u", b);
        fprintf(stderr, "  bloque %-3u %6.1f MiB desde el nodo %d\n", b, len / 1048576.0, dsm_home_of(m));
        for (uint64_t o = 0; o < len; o += IOBUF) {
            size_t n = len - o < IOBUF ? len - o : IOBUF;
            dsm_err_t e = dsm_read(buf, m + o, n); CHECK(e == 0, "dsm_read del bloque %u: %s", b, dsm_strerror(e));
            if (!nfirst) { nfirst = n < 16 ? n : 16; memcpy(first, buf, nfirst); }
            crc = crc32u(crc, buf, n); if (out) CHECK(fwrite(buf, 1, n, out) == n, "escritura de %s", out_path);
        }
    }
    if (out) fclose(out);
    free(buf);
    double dt = mon_now() - t0; int ok = crc == h.crc;
    printf("\n== SALIDA ==\n  '%s': %lu bytes traídos de %u bloque(s) en los nodos de memoria, tipo %s\n", name, (unsigned long)h.size, h.nblk, ftype(first, nfirst));
    hexline("  primeros bytes:", first, nfirst);
    printf("  CRC32 %08x, el guardado era %08x: %s\n", crc, h.crc, ok ? "IDÉNTICO" : "DISTINTO");
    if (out) printf("  copia escrita en %s   (ábrala para verla:  xdg-open %s   o compárela:  cmp original %s)\n", out_path, out_path, out_path);
    else printf("  (para tener la copia en disco:  leer %s <archivo_salida>)\n", name);
    printf("\n"); fflush(stdout);
    fprintf(stderr, "%s leído '%s': %lu bytes por la red, crc32=%08x (esperado %08x), %.2f s (%.1f MiB/s)%s%s\n", ok ? "PASS" : "FAIL",
            name, (unsigned long)h.size, crc, h.crc, dt, h.size / 1048576.0 / dt, out ? "; copia en " : "", out ? out_path : "");
    return ok ? 0 : 1;
}
static int borrar(const char *name) {
    char t[DSM_TAG_LEN]; tag_index(t, name);
    index_t *ix = dsm_find(t, NULL); CHECK(ix, "no hay ningún archivo '%s' en la DSM", name);
    index_t h; CHECK(dsm_read(&h, ix, sizeof h) == 0 && h.magic == MAGIC, "índice inválido");
    for (uint32_t b = 0; b < h.nblk; b++) { tag_block(t, name, b); void *m = dsm_find(t, NULL); if (m) dsm_free(m); }
    dsm_free(ix);
    fprintf(stderr, "PASS borrado '%s' (%.1f MiB liberados en los nodos de memoria)\n", name, h.size / 1048576.0);
    return 0;
}
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "uso: filestore <conf> <nodo> guardar <archivo> [nombre] | leer <nombre> [salida] | borrar <nombre>\n"); return 2; }
    mon_start(argv[1], atoi(argv[2]), 4);
    int rc = 2; const char *op = argv[3];
    if (!strcmp(op, "guardar") && argc > 4 && mon_local_only() && dsm_node_count() > dsm_app_nodes()) {
        fprintf(stderr, "ERROR: no hay nodos de memoria en línea: el archivo no quedaría guardado al terminar. Encienda al menos uno (./lab.sh memoria)\n");
        rc = 1;
    } else if (!strcmp(op, "guardar") && argc > 4) rc = guardar(argv[4], argc > 5 ? argv[5] : base_name(argv[4]));
    else if (!strcmp(op, "leer") && argc > 4) rc = leer(argv[4], argc > 5 ? argv[5] : NULL);
    else if (!strcmp(op, "borrar") && argc > 4) rc = borrar(argv[4]);
    else fprintf(stderr, "operación inválida: %s\n", op);
    mon_stats();
    dsm_finalize(); return rc;
}
