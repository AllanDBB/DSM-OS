/* dsmctl — consulta el estado de un nodo o de todos:
 *   dsmctl [-c dsm.conf] -n ID {nodes|stats|pages [gpn [n]]|allocs|resumen|ping}
 *   dsmctl [-c dsm.conf] all  {nodes|stats|pages|allocs}      (consulta a cada nodo de la configuración)
 *   dsmctl [-c dsm.conf] panel [segundos]                      panel del monitor: todos los nodos y lo guardado
 *                                                              en la DSM, se refresca cada N s (0 = una vez) */
#include "../src/internal.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <time.h>

static char *fetch(const dsm_config_t *c, int node, const char *cmd, int quiet) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval tv = {3, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(cfg_port(c, 2, node)), .sin_addr.s_addr = c->nodes[node].ip4};
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) {
        if (!quiet) fprintf(stderr, "dsmctl: no se puede conectar al nodo %d (%s:%u): %s\n", node, c->nodes[node].host, ntohs(a.sin_port), strerror(errno));
        close(fd); return NULL; }
    char line[300]; snprintf(line, sizeof line, "%s\n", cmd); send(fd, line, strlen(line), MSG_NOSIGNAL);
    char buf[4096]; size_t cap = 1, len = 0; char *all = calloc(1, 1); ssize_t n;
    while ((n = recv(fd, buf, sizeof buf, 0)) > 0) { if (len + n + 1 > cap) { cap = (len + n + 1) * 2; all = realloc(all, cap); } memcpy(all + len, buf, n); len += n; all[len] = 0;
        if (len >= 2 && !strcmp(all + len - 2, ".\n") && (len == 2 || all[len - 3] == '\n')) break; }
    if (len >= 2) all[len - 2] = 0;
    close(fd); return all;
}
static int query(const dsm_config_t *c, int node, const char *cmd) {
    char *r = fetch(c, node, cmd, 0); if (!r) return 1; fputs(r, stdout); free(r); return 0;
}

/* ---------- panel ---------- */
typedef struct { char tag[24]; unsigned owner, pid, total, pages; char homes[64]; } grp_t;
static int grp_cmp(const void *a, const void *b) { return strcmp(((const grp_t *)a)->tag, ((const grp_t *)b)->tag); }
static volatile sig_atomic_t stop;
static void on_int(int s) { (void)s; stop = 1; }

static void panel_once(const dsm_config_t *c, const char *conf) {
    static grp_t g[512]; int ng = 0; double used = 0, cap = 0; int alive = 0;
    double mib = c->page_size / 1048576.0;
    time_t t = time(NULL); char hh[16]; strftime(hh, sizeof hh, "%H:%M:%S", localtime(&t));
    printf("== Panel del DSM  (%s, %u nodos, %.0f MiB por nodo)  %s ==========================\n", conf, c->n_nodes, c->node_mem_pages * mib, hh);
    printf("NODO  IP               PROGRAMA    PID      CONEX  SEGMENTO USADO          COPIAS  FALLAS     PÁG.ENV    PÁG.REC  LAT.MEDIA  ACTIVO\n");
    for (uint32_t n = 0; n < c->n_nodes; n++) {
        char *r = fetch(c, (int)n, "resumen", 1);
        if (!r || strncmp(r, "R ", 2)) { printf("%4u  %-15s  %s\n", n, c->nodes[n].host, r ? "(versión vieja del DSM: no entiende 'resumen')" :
                   n < c->app_nodes ? "-- monitor: libre (aquí corre una aplicación cuando se lanza) --" : "-- no responde (nodo de memoria apagado) --"); free(r); continue; }
        int id, pid; char prog[32], conx[16]; double u, tot; unsigned cop, tmo; unsigned long fl, ps, pr, lat, up;
        if (sscanf(r, "R %d %31s %d %15s %lf %lf %u %lu %lu %lu %lu %u %lu", &id, prog, &pid, conx, &u, &tot, &cop, &fl, &ps, &pr, &lat, &tmo, &up) == 13) {
            char seg[32]; snprintf(seg, sizeof seg, "%.1f / %.1f MiB", u, tot);
            printf("%4u  %-15s  %-10s  %-7d  %-5s  %-22s  %6u  %-9lu  %-9lu  %-9lu  %6lu us  %lu s%s\n", n, c->nodes[n].host, prog, pid, conx, seg, cop, fl, ps, pr, lat, up, tmo ? "  (tiempos agotados!)" : "");
            used += u; cap += tot; alive++;
        }
        for (char *l = strtok(r, "\n"); l; l = strtok(NULL, "\n")) {           /* tramos alojados en este nodo */
            int hn; char tag[24]; unsigned on, op, np, tp, fs;
            if (sscanf(l, "A %d %23s %u %u %u %u %u", &hn, tag, &on, &op, &np, &tp, &fs) != 7) continue;
            int k = 0; while (k < ng && !(strcmp(g[k].tag, tag) == 0 && g[k].owner == on && g[k].pid == op && g[k].total == tp)) k++;
            if (k == ng) { if (ng == 512) continue; memset(&g[k], 0, sizeof g[k]); snprintf(g[k].tag, sizeof g[k].tag, "%s", tag); g[k].owner = on; g[k].pid = op; g[k].total = tp; ng++; }
            g[k].pages += np; size_t L = strlen(g[k].homes); if (L < sizeof g[k].homes - 4) snprintf(g[k].homes + L, sizeof g[k].homes - L, "%s%d", L ? "," : "", hn);
        }
        free(r);
    }
    printf("Memoria compartida usada: %.1f de %.1f MiB  (%d de %u nodos responden)\n", used, cap, alive, c->n_nodes);
    printf("\n== Lo que hay guardado en la DSM ==================================================\n");
    int partial = 0; qsort(g, ng, sizeof g[0], grp_cmp);
    if (!ng) printf("(nada: no hay asignaciones vivas)\n");
    else printf("ETIQUETA                NODO(S) HOGAR      TAMAÑO        CREADA POR\n");
    for (int k = 0; k < ng; k++) {
        char sz[24]; double b = g[k].total * mib; if (g[k].pages < g[k].total) partial = 1;
        if (b < 1) snprintf(sz, sizeof sz, "%.0f KiB%s", b * 1024, g[k].pages < g[k].total ? "*" : "");
        else snprintf(sz, sizeof sz, "%.1f MiB%s", b, g[k].pages < g[k].total ? "*" : "");
        printf("%-22s  %-17s  %-12s  nodo %u (pid %u)\n", g[k].tag, g[k].homes, sz, g[k].owner, g[k].pid);
    }
    if (partial) printf("(* = falta algún pedazo: su nodo hogar no respondió)\n");
}

int main(int argc, char **argv) {
    const char *conf = getenv("DSM_CONF") ? getenv("DSM_CONF") : "./dsm.conf"; int node = -1, i = 1, all = 0;
    for (; i < argc && argv[i][0] == '-'; i++) { if (!strcmp(argv[i], "-c") && i + 1 < argc) conf = argv[++i]; else if (!strcmp(argv[i], "-n") && i + 1 < argc) node = atoi(argv[++i]); else break; }
    dsm_config_t c; uint32_t crc; char err[256];
    if (i < argc && !strcmp(argv[i], "panel")) {
        if (cfg_load(conf, &c, &crc, err, sizeof err)) { fprintf(stderr, "dsmctl: %s\n", err); return 1; }
        int every = i + 1 < argc ? atoi(argv[i + 1]) : 2;
        if (every <= 0) { panel_once(&c, conf); return 0; }
        signal(SIGINT, on_int); signal(SIGPIPE, SIG_IGN);
        while (!stop) { printf("\033[H\033[2J"); panel_once(&c, conf); printf("\n(se actualiza cada %d s; Ctrl+C para salir)\n", every); fflush(stdout);
            for (int k = 0; k < every * 10 && !stop; k++) usleep(100000); }
        return 0;
    }
    if (i < argc && !strcmp(argv[i], "all")) { all = 1; i++; }
    if ((node < 0 && !all) || i >= argc) { fprintf(stderr, "uso: dsmctl [-c dsm.conf] {-n NODO | all} {nodes|stats|pages [gpn [n]]|allocs|resumen|ping}\n       dsmctl [-c dsm.conf] panel [segundos]\n"); return 2; }
    if (cfg_load(conf, &c, &crc, err, sizeof err)) { fprintf(stderr, "dsmctl: %s\n", err); return 1; }
    char cmd[256] = ""; for (; i < argc; i++) { strncat(cmd, argv[i], sizeof cmd - strlen(cmd) - 2); strcat(cmd, " "); } cmd[strlen(cmd) - 1] = 0;
    if (all) { int rc = 0; for (uint32_t n = 0; n < c.n_nodes; n++) rc |= query(&c, n, cmd); return rc; }
    if (node >= (int)c.n_nodes) { fprintf(stderr, "dsmctl: nodo %d no está en la configuración\n", node); return 1; }
    return query(&c, node, cmd);
}
