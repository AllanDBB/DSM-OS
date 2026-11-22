/* dsmctl — consulta el estado de un nodo o de todos:
 *   dsmctl [-c dsm.conf] -n ID {nodes|stats|pages [gpn [n]]|allocs|ping}
 *   dsmctl [-c dsm.conf] all  {nodes|stats|pages|allocs}      (consulta a cada nodo de la configuración) */
#include "../src/internal.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
static int query(const dsm_config_t *c, int node, const char *cmd) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval tv = {3, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(cfg_port(c, 2, node)), .sin_addr.s_addr = c->nodes[node].ip4};
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) { fprintf(stderr, "dsmctl: no se puede conectar al nodo %d (%s:%u): %s\n", node, c->nodes[node].host, ntohs(a.sin_port), strerror(errno)); close(fd); return 1; }
    char line[300]; snprintf(line, sizeof line, "%s\n", cmd); send(fd, line, strlen(line), 0);
    char buf[4096]; size_t cap = 0, len = 0; char *all = NULL; ssize_t n;
    while ((n = recv(fd, buf, sizeof buf, 0)) > 0) { if (len + n + 1 > cap) { cap = (len + n + 1) * 2; all = realloc(all, cap); } memcpy(all + len, buf, n); len += n; all[len] = 0;
        if (len >= 2 && !strcmp(all + len - 2, ".\n") && (len == 2 || all[len - 3] == '\n')) break; }
    if (len >= 2) all[len - 2] = 0;
    fputs(all ? all : "", stdout); free(all); close(fd); return 0;
}
int main(int argc, char **argv) {
    const char *conf = getenv("DSM_CONF") ? getenv("DSM_CONF") : "./dsm.conf"; int node = -1, i = 1, all = 0;
    for (; i < argc && argv[i][0] == '-'; i++) { if (!strcmp(argv[i], "-c") && i + 1 < argc) conf = argv[++i]; else if (!strcmp(argv[i], "-n") && i + 1 < argc) node = atoi(argv[++i]); else break; }
    if (i < argc && !strcmp(argv[i], "all")) { all = 1; i++; }
    if ((node < 0 && !all) || i >= argc) { fprintf(stderr, "uso: dsmctl [-c dsm.conf] {-n NODO | all} {nodes|stats|pages [gpn [n]]|allocs|ping}\n"); return 2; }
    dsm_config_t c; uint32_t crc; char err[256];
    if (cfg_load(conf, &c, &crc, err, sizeof err)) { fprintf(stderr, "dsmctl: %s\n", err); return 1; }
    char cmd[256] = ""; for (; i < argc; i++) { strncat(cmd, argv[i], sizeof cmd - strlen(cmd) - 2); strcat(cmd, " "); } cmd[strlen(cmd) - 1] = 0;
    if (all) { int rc = 0; for (uint32_t n = 0; n < c.n_nodes; n++) rc |= query(&c, n, cmd); return rc; }
    if (node >= (int)c.n_nodes) { fprintf(stderr, "dsmctl: nodo %d no está en la configuración\n", node); return 1; }
    return query(&c, node, cmd);
}
