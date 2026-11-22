/* http.c — página HTML de estado por nodo (http_enable=1). Sin dependencias: sockets y texto.
 *   /            estado de ESTE nodo (nodos, estadísticas, asignaciones, tabla de páginas)
 *   /global      resumen de TODOS los nodos (cada nodo se consulta por su canal de control)
 *   /node/N      estado del nodo N
 * Se refresca sola cada 3 s. Con varios nodos en una misma máquina, cada uno usa su propio puerto http. */
#include "internal.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>

static pthread_t http_t;
static void esc(FILE *o, const char *s) { for (; *s; s++) { if (*s == '<') fputs("&lt;", o); else if (*s == '>') fputs("&gt;", o); else if (*s == '&') fputs("&amp;", o); else fputc(*s, o); } }
static void section(FILE *o, int node, const char *title, const char *cmd) {
    char *mem; size_t ml; FILE *t = open_memstream(&mem, &ml);
    if (ctl_query(node, cmd, t) != 0) fprintf(t, "(nodo %d sin respuesta)\n", node);
    fclose(t); fprintf(o, "<h3>%s</h3><pre>", title); esc(o, mem); fputs("</pre>\n", o); free(mem);
}
static void page_head(FILE *o, const char *title) {
    fprintf(o, "<!doctype html><html><head><meta charset=utf-8><meta http-equiv=refresh content=3><title>DSM — %s</title>"
               "<style>body{font:14px system-ui,sans-serif;margin:20px;background:#f7f7f9;color:#222}pre{background:#fff;border:1px solid #ddd;padding:10px;overflow:auto;font:12px ui-monospace,monospace}"
               "h1{font-size:20px}h3{margin:18px 0 4px}a{margin-right:12px}</style></head><body><h1>DSM — %s</h1>"
               "<p><a href=/>Este nodo (%d)</a><a href=/global>Todo el sistema</a>", title, title, G.self);
    for (uint32_t i = 0; i < G.cfg.n_nodes; i++) fprintf(o, "<a href=/node/%u>nodo %u</a>", i, i);
    fputs("</p>\n", o);
}
static void *http_conn(void *arg) {
    int fd = (int)(intptr_t)arg; struct timeval tv = {2, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char req[1024]; ssize_t n = recv(fd, req, sizeof req - 1, 0);
    if (n > 0) {
        req[n] = 0; char path[256] = "/"; sscanf(req, "GET %255s", path);
        char *mem; size_t ml; FILE *o = open_memstream(&mem, &ml); int code = 200;
        int node = -1; if (!strncmp(path, "/node/", 6)) node = atoi(path + 6);
        if (!strcmp(path, "/") || node >= 0) {
            if (node < 0) node = G.self;
            char title[64]; snprintf(title, sizeof title, "nodo %d", node); page_head(o, title);
            section(o, node, "Nodos", "nodes"); section(o, node, "Estadísticas", "stats");
            section(o, node, "Asignaciones (procesos y orden de páginas)", "allocs"); section(o, node, "Tabla de páginas (primeras 128)", "pages 0 128");
        } else if (!strcmp(path, "/global")) {
            page_head(o, "sistema completo"); section(o, G.self, "Nodos (vista del nodo local)", "nodes");
            for (uint32_t i = 0; i < G.cfg.n_nodes; i++) { char t[64]; snprintf(t, sizeof t, "Nodo %u — estadísticas", i); section(o, i, t, "stats"); snprintf(t, sizeof t, "Nodo %u — asignaciones", i); section(o, i, t, "allocs");
                snprintf(t, sizeof t, "Nodo %u — tabla de páginas (primeras 32)", i); section(o, i, t, "pages 0 32"); }
        } else { code = 404; fputs("<h1>404</h1>", o); }
        fputs("</body></html>\n", o); fclose(o);
        char hdr[200]; int hl = snprintf(hdr, sizeof hdr, "HTTP/1.0 %d %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", code, code == 200 ? "OK" : "Not Found", ml);
        send(fd, hdr, hl, MSG_NOSIGNAL); size_t off = 0; while (off < ml) { ssize_t w = send(fd, mem + off, ml - off, MSG_NOSIGNAL); if (w <= 0) break; off += w; }
        free(mem);
    }
    close(fd); return NULL;
}
static int hfd;
static void *http_thread(void *arg) {
    (void)arg;
    while (G.running) {
        struct pollfd p = {hfd, POLLIN, 0}; if (poll(&p, 1, 200) <= 0) continue;
        int fd = accept(hfd, NULL, NULL); if (fd < 0) continue;
        pthread_t t; if (pthread_create(&t, NULL, http_conn, (void *)(intptr_t)fd) == 0) pthread_detach(t); else close(fd);
    }
    close(hfd); return NULL;
}
int http_start(void) {
    hfd = socket(AF_INET, SOCK_STREAM, 0); int one = 1; setsockopt(hfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(cfg_port(&G.cfg, 3, G.self))}; inet_pton(AF_INET, G.cfg.http_bind, &a.sin_addr);
    if (bind(hfd, (struct sockaddr *)&a, sizeof a) || listen(hfd, 8)) { LOG(0, "http: no se puede escuchar en %s:%u: %s", G.cfg.http_bind, cfg_port(&G.cfg, 3, G.self), strerror(errno)); return -1; }
    LOG(1, "página HTML en http://%s:%u/", G.cfg.http_bind, cfg_port(&G.cfg, 3, G.self));
    return pthread_create(&http_t, NULL, http_thread, NULL);
}
