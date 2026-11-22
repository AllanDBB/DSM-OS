#include "internal.h"
#include <arpa/inet.h>
dsm_g_t G;

uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ULL + t.tv_nsec; }
uint64_t now_ms(void) { return now_ns() / 1000000ULL; }

uint32_t crc32_buf(uint32_t crc, const void *buf, size_t n) {
    static uint32_t tab[256]; static int init;
    if (!init) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; } init = 1; }
    const uint8_t *p = buf; crc = ~crc;
    while (n--) crc = tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void dsm_log(int lvl, const char *fmt, ...) {
    static const char *nm[] = {"ERR", "INF", "DBG"};
    FILE *f = G.logf ? G.logf : stderr; va_list ap; va_start(ap, fmt);
    char buf[512]; vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    fprintf(f, "[nodo %d %6.3f %s] %s\n", G.self, (now_ms() - G.start_ms) / 1000.0, nm[lvl < 0 ? 0 : lvl > 2 ? 2 : lvl], buf);
    fflush(f);
}

const char *dsm_strerror(dsm_err_t e) {
    switch (e) {
    case DSM_OK: return "ok"; case DSM_E_INVAL: return "argumento inválido"; case DSM_E_NO_MEM: return "sin memoria compartida disponible";
    case DSM_E_NO_RUN: return "no hay un tramo contiguo libre"; case DSM_E_BUSY: return "ocupado"; case DSM_E_TIMEOUT: return "tiempo agotado";
    case DSM_E_NODE_DOWN: return "nodo caído"; case DSM_E_NOT_ALLOC: return "página no asignada"; case DSM_E_NOT_OWNER: return "no es el dueño";
    case DSM_E_PROTO: return "error de protocolo"; case DSM_E_CONFIG: return "configuración incompatible"; case DSM_E_NOT_INIT: return "DSM no inicializado";
    case DSM_E_ALREADY: return "ya inicializado"; case DSM_E_IO: return "error de E/S"; case DSM_E_VERSION: return "versión de protocolo incompatible";
    case DSM_E_LOST: return "página perdida"; default: return "error desconocido"; }
}

static __thread dsm_err_t tl_errno;
void dsm_set_errno(dsm_err_t e) { tl_errno = e; }
dsm_err_t dsm_errno(void) { return tl_errno; }

/* espera un semáforo hasta un instante de CLOCK_MONOTONIC (inmune a cambios del reloj de pared, p. ej. NTP) */
int sem_wait_until(sem_t *s, uint64_t deadline_ns) {
    for (;;) {
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 30))
        struct timespec ts = {(time_t)(deadline_ns / 1000000000ULL), (long)(deadline_ns % 1000000000ULL)};
        int r = sem_clockwait(s, CLOCK_MONOTONIC, &ts);
#else
        uint64_t now = now_ns(), left = deadline_ns > now ? deadline_ns - now : 0; struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t ns = (uint64_t)ts.tv_nsec + left; ts.tv_sec += ns / 1000000000ULL; ts.tv_nsec = ns % 1000000000ULL;
        int r = sem_timedwait(s, &ts);
#endif
        if (r == 0 || errno != EINTR) return r;
    }
}
