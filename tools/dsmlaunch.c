/* dsmlaunch — ejecución distribuida de procesos (extra 1 del enunciado).
 *
 *   dsmlaunch [-c conf] -n ID serve          en cada computadora: queda esperando órdenes (puerto port_base+4*max_nodes+ID)
 *   dsmlaunch [-c conf] all APP [args...]    desde cualquier computadora: arranca APP a la vez en todos los nodos de la
 *                                            configuración y muestra la salida de cada uno con el prefijo [nodo N]
 *
 * APP es un subcomando de lab.sh permitido (mm, sort, archivo, basic). El servidor ejecuta "./lab.sh APP args" con
 * NODO=<su id>, así cada proceso usa la DSM con su número de nodo. Primero se conecta con TODOS los servidores y, solo si
 * todos responden, envía la orden; así nunca queda una aplicación esperando a un nodo que no arrancó. Ctrl+C en el
 * coordinador cierra las conexiones y cada servidor termina su proceso (SIGTERM).
 * Protocolo (texto): coordinador -> "RUN app arg...\n"; servidor -> líneas de salida ... y al final "EXIT código\n". */
#include "../src/internal.h"
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>

#define KIND_LAUNCH 4
static const char *conf_path; static dsm_config_t C; static int self = -1;
static pthread_mutex_t out_mu = PTHREAD_MUTEX_INITIALIZER;

static int allowed(const char *app) { return !strcmp(app, "mm") || !strcmp(app, "sort") || !strcmp(app, "archivo") || !strcmp(app, "basic"); }
static int send_str(int fd, const char *s) { size_t n = strlen(s); while (n) { ssize_t r = send(fd, s, n, MSG_NOSIGNAL); if (r <= 0) return -1; s += r; n -= r; } return 0; }

/* ---------- servidor (uno por computadora) ---------- */
static void serve_one(int fd, const char *peer) {
    char line[1024]; size_t len = 0; ssize_t r;
    while (len < sizeof line - 1 && (r = recv(fd, line + len, 1, 0)) == 1 && line[len] != '\n') len++;
    line[len] = 0;
    char *argv[40]; int argc = 0; for (char *t = strtok(line, " \t\r"); t && argc < 36; t = strtok(NULL, " \t\r")) argv[argc++] = t;
    if (argc < 2 || strcmp(argv[0], "RUN") || !allowed(argv[1])) { send_str(fd, "ERROR orden no permitida\nEXIT 2\n"); return; }
    for (int i = 2; i < argc; i++) if (strchr(argv[i], '/') && strcmp(argv[1], "archivo")) { send_str(fd, "ERROR argumento inválido\nEXIT 2\n"); return; }
    fprintf(stderr, "\n=== orden de %s: %s", peer, argv[1]); for (int i = 2; i < argc; i++) fprintf(stderr, " %s", argv[i]); fprintf(stderr, " ===\n");
    int p[2]; if (pipe(p)) { send_str(fd, "ERROR pipe\nEXIT 1\n"); return; }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]); close(fd);
        char id[16]; snprintf(id, sizeof id, "%d", self); setenv("NODO", id, 1); setenv("CONF", conf_path, 1);
        char *av[42] = {"sh", "./lab.sh"}; int k = 2; for (int i = 1; i < argc; i++) av[k++] = argv[i]; av[k] = NULL;
        execvp("sh", av); _exit(127);
    }
    close(p[1]);
    struct pollfd pf[2] = {{p[0], POLLIN, 0}, {fd, POLLIN, 0}}; char buf[4096]; int alive = 1;
    for (;;) {
        if (poll(pf, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        if (pf[1].revents) { char c; if (recv(fd, &c, 1, MSG_DONTWAIT) <= 0 && alive) {        /* el coordinador se fue */
                fprintf(stderr, "=== el coordinador cerró la conexión: se detiene el proceso ===\n"); kill(pid, SIGTERM); alive = 0; pf[1].fd = -1; } }
        if (pf[0].revents) { ssize_t n = read(p[0], buf, sizeof buf); if (n <= 0) break;
            if (write(2, buf, n) < 0) { /* sin terminal: se ignora */ }
            if (alive && pf[1].fd >= 0) { size_t o = 0; while (o < (size_t)n) { ssize_t w = send(fd, buf + o, n - o, MSG_NOSIGNAL); if (w <= 0) { alive = 0; pf[1].fd = -1; kill(pid, SIGTERM); break; } o += w; } } }
    }
    close(p[0]); int st = 0; waitpid(pid, &st, 0);
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    char e[32]; snprintf(e, sizeof e, "\nEXIT %d\n", code); send_str(fd, e);
    fprintf(stderr, "=== terminó con código %d; esperando la próxima orden ===\n", code);
}
static int do_serve(void) {
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    uint16_t port = cfg_port(&C, KIND_LAUNCH, self);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)}; inet_pton(AF_INET, C.bind_addr, &a.sin_addr);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4)) { fprintf(stderr, "dsmlaunch: no se puede escuchar en el puerto %u: %s\n", port, strerror(errno)); return 1; }
    fprintf(stderr, "Nodo %d listo y esperando órdenes (puerto %u). Desde cualquier computadora: ./lab.sh todos mm\n"
                    "Ctrl+C para salir.\n", self, port);
    for (;;) {
        struct sockaddr_in pa; socklen_t pl = sizeof pa; int fd = accept4(s, (struct sockaddr *)&pa, &pl, SOCK_CLOEXEC);
        if (fd < 0) { if (errno == EINTR) continue; break; }
        char peer[64]; inet_ntop(AF_INET, &pa.sin_addr, peer, sizeof peer);
        serve_one(fd, peer); close(fd);                         /* una orden a la vez: la app usa los puertos del nodo */
    }
    return 0;
}

/* ---------- coordinador ---------- */
typedef struct { int node, fd, code; char cmd[1024]; } job_t;
static void *relay(void *v) {
    job_t *j = v; char buf[4096], line[8192]; size_t ll = 0; ssize_t n; j->code = -1;
    if (send_str(j->fd, j->cmd)) { j->code = 255; return NULL; }
    while ((n = recv(j->fd, buf, sizeof buf, 0)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] != '\n' && ll < sizeof line - 1) { line[ll++] = buf[i]; continue; }
            line[ll] = 0; ll = 0;
            if (!strncmp(line, "EXIT ", 5)) { j->code = atoi(line + 5); continue; }
            if (!line[0]) continue;
            pthread_mutex_lock(&out_mu); printf("[nodo %d] %s\n", j->node, line); fflush(stdout); pthread_mutex_unlock(&out_mu);
        }
    return NULL;
}
static int do_all(int argc, char **argv) {
    if (argc < 1 || !allowed(argv[0])) { fprintf(stderr, "dsmlaunch: aplicación no permitida (use mm, sort, archivo o basic)\n"); return 2; }
    int n = (int)C.n_nodes; job_t *J = calloc(n, sizeof *J); int missing = 0;
    for (int i = 0; i < n; i++) {                           /* fase 1: conectar con todos antes de lanzar nada */
        J[i].node = i; J[i].fd = socket(AF_INET, SOCK_STREAM, 0);
        struct timeval tv = {3, 0}; setsockopt(J[i].fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(cfg_port(&C, KIND_LAUNCH, i)), .sin_addr.s_addr = C.nodes[i].ip4};
        if (connect(J[i].fd, (struct sockaddr *)&a, sizeof a)) {
            fprintf(stderr, "  nodo %d (%s): NO responde (%s). ¿Corre './lab.sh nodo' en esa computadora?\n", i, C.nodes[i].host, strerror(errno));
            close(J[i].fd); J[i].fd = -1; missing++; }
        else fprintf(stderr, "  nodo %d (%s): listo\n", i, C.nodes[i].host);
    }
    if (missing) {
        fprintf(stderr, "No se lanzó nada: faltan %d nodo(s). Arranque './lab.sh nodo' en ellos o quítelos de [nodes].\n", missing);
        for (int i = 0; i < n; i++) if (J[i].fd >= 0) close(J[i].fd);
        return 1;
    }
    for (int i = 0; i < n; i++) {                           /* archivo: solo el nodo 0 recibe la ruta del archivo de entrada */
        int k = snprintf(J[i].cmd, sizeof J[i].cmd, "RUN %s", argv[0]);
        int na = !strcmp(argv[0], "archivo") && i != 0 ? 1 : argc;
        for (int a = 1; a < na; a++) k += snprintf(J[i].cmd + k, sizeof J[i].cmd - k, " %s", argv[a]);
        snprintf(J[i].cmd + k, sizeof J[i].cmd - k, "\n");
    }
    fprintf(stderr, "Lanzando '%s' en %d nodos...\n", argv[0], n);
    pthread_t *th = calloc(n, sizeof *th);
    for (int i = 0; i < n; i++) pthread_create(&th[i], NULL, relay, &J[i]);
    for (int i = 0; i < n; i++) pthread_join(th[i], NULL);
    int bad = 0; fprintf(stderr, "\n== Resultado ==\n");
    for (int i = 0; i < n; i++) { fprintf(stderr, "  nodo %d: %s (código %d)\n", i, J[i].code == 0 ? "OK" : "FALLÓ", J[i].code); if (J[i].code) bad++; }
    return bad ? 1 : 0;
}

int main(int argc, char **argv) {
    conf_path = getenv("CONF") ? getenv("CONF") : "lab.conf"; int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) { if (!strcmp(argv[i], "-c") && i + 1 < argc) conf_path = argv[++i]; else if (!strcmp(argv[i], "-n") && i + 1 < argc) self = atoi(argv[++i]); else break; }
    if (i >= argc) { fprintf(stderr, "uso: dsmlaunch [-c conf] -n ID serve | dsmlaunch [-c conf] all APP [args]\n"); return 2; }
    uint32_t crc; char err[256];
    if (cfg_load(conf_path, &C, &crc, err, sizeof err)) { fprintf(stderr, "dsmlaunch: %s\n", err); return 1; }
    if (!strcmp(argv[i], "serve")) {
        if (self < 0 || self >= (int)C.n_nodes) { fprintf(stderr, "dsmlaunch: falta -n ID válido\n"); return 2; }
        signal(SIGPIPE, SIG_IGN); return do_serve(); }
    if (!strcmp(argv[i], "all")) { signal(SIGPIPE, SIG_IGN); return do_all(argc - i - 1, argv + i + 1); }
    fprintf(stderr, "dsmlaunch: orden desconocida '%s'\n", argv[i]); return 2;
}
