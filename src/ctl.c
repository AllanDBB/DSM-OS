/* ctl.c — canal de control (dsmctl y página HTML): una línea de comando, respuesta de texto terminada en ".\n".
 * Comandos: nodes, stats, pages [gpn [n]], allocs, resumen, ping.  Cada conexión se atiende en su propio hilo para que
 * dos nodos puedan consultarse mutuamente sin interbloqueo. */
#include "internal.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>

static pthread_t ctl_t;
static const char *state_name(int s) { static const char *n[] = {"OFFLINE", "JOINING", "ONLINE", "SUSPECT", "DOWN"}; return s >= 0 && s < 5 ? n[s] : "?"; }

static void cmd_nodes(FILE *o) {
    fprintf(o, "== Nodos (visto desde el nodo %d) =====================================================\n", G.self);
    fprintf(o, "NODO  IP              ESTADO   MEM(pág)  LIBRES  RESIDENTES  ÚLT.HEARTBEAT\n");
    for (uint32_t i = 0; i < G.cfg.n_nodes; i++) {
        dsm_node_info_t n; dsm_node_info((int)i, &n);
        char hb[32]; if ((int)i == G.self) snprintf(hb, sizeof hb, "(este nodo)"); else if (n.state == ND_ONLINE || n.state == ND_SUSPECT || n.state == ND_DOWN) snprintf(hb, sizeof hb, "hace %.1f s", n.last_hb_ms / 1000.0); else snprintf(hb, sizeof hb, "-");
        if (n.state == ND_ONLINE || (int)i == G.self || n.state == ND_SUSPECT)
            fprintf(o, "%4u  %-14s  %-7s  %8u  %6u  %10u  %s\n", i, n.ip, state_name(n.state), n.mem_pages, n.free_pages, n.resident_pages, hb);
        else fprintf(o, "%4u  %-14s  %-7s  %8s  %6s  %10s  %s\n", i, n.ip, state_name(n.state), "-", "-", "-", hb);
    }
}
static void cmd_stats(FILE *o) {
    dsm_stats_t s; dsm_get_stats(&s);
    fprintf(o, "== Estadísticas del nodo %d (activo %u s) ============================================\n", G.self, s.uptime_s);
    fprintf(o, "fallas de lectura      %lu\nfallas de escritura    %lu\nmejoras S->M           %lu\n", s.read_faults, s.write_faults, s.upgrade_faults);
    fprintf(o, "páginas enviadas       %lu\npáginas recibidas      %lu\n", s.pages_sent, s.pages_recv);
    fprintf(o, "INVALIDATE enviados    %lu\nINVALIDATE recibidos   %lu\nFETCH enviados/recib.  %lu / %lu\n", s.invalidates_sent, s.invalidates_recv, s.fetches_sent, s.fetches_recv);
    fprintf(o, "WRITEBACK enviados     %lu\n", s.writebacks);
    fprintf(o, "mensajes tx/rx         %lu / %lu\nbytes tx/rx            %lu / %lu\n", s.msgs_tx, s.msgs_rx, s.bytes_tx, s.bytes_rx);
    fprintf(o, "latencia de falla      media %lu us, máx %lu us\ntiempos agotados       %lu\n", s.fault_lat_us_avg, s.fault_lat_us_max, s.timeouts);
    fprintf(o, "páginas I/S/M          %u / %u / %u\nsegmento propio        %u asignadas, %u libres\npáginas residentes     %u (remotas)\n",
            s.pages_I, s.pages_S, s.pages_M, s.pages_home_alloc, s.pages_home_free, s.pages_resident);
}
static const char *tag_of(uint32_t alloc_id) {
    for (uint32_t i = 0; i < G.cfg.max_allocs; i++) if (G.allocs[i].npages && G.allocs[i].alloc_id == alloc_id) return G.allocs[i].tag;
    return "";
}
/* filas = cuántas páginas con contenido mostrar (las libres del segmento propio y las inválidas ajenas se omiten) */
static void cmd_pages(FILE *o, uint64_t from, uint32_t count) {
    uint32_t shown = 0; if (count > 4096) count = 4096;
    fprintf(o, "== Tabla de páginas del nodo %d (páginas de su segmento y copias remotas residentes) ===\n", G.self);
    fprintf(o, "GPN     DIRECCIÓN          HOGAR  LOCAL  DIR       DUEÑO  COPIAS      VER  ASIGNACIÓN  ORDEN  ETIQUETA\n");
    static const char *sn[] = {"I", "S", "M", "IS_P", "IM_P", "SM_P", "MI_P"}; static const char *dn[] = {"LIBRE", "RESERV", "SHARED", "MODIF", "PERDIDA"};
    pthread_mutex_lock(&G.big);
    for (uint64_t g = from; g < G.total_pages && shown < count; g++) {
        uint64_t home = g / G.S; int st = G.pt[g].state;
        if ((int)home == G.self) { dir_entry_t *d = &G.dir[g - home * G.S];
            if (d->dstate == DIR_FREE) continue;
            shown++;
            char ow[8]; if (d->dstate == DIR_MODIFIED) snprintf(ow, sizeof ow, "%u", d->owner); else strcpy(ow, "-");
            fprintf(o, "%-7lu 0x%012lx  %5lu  %-5s  %-8s  %5s  0x%08x  %-3u  %08x    %-5u  %s\n",
                    (unsigned long)g, (unsigned long)(G.cfg.gas_base + g * G.P), (unsigned long)home, sn[st], dn[d->dstate > 4 ? 0 : d->dstate], ow, d->copyset, d->version % 1000, d->alloc_id, d->seq, tag_of(d->alloc_id));
        } else if (st != PS_I && ++shown) fprintf(o, "%-7lu 0x%012lx  %5lu  %-5s  %-8s  %5s  %-10s  %-3u\n", (unsigned long)g, (unsigned long)(G.cfg.gas_base + g * G.P), (unsigned long)home, sn[st], "(copia)", "?", "-", G.pt[g].version % 1000);
    }
    pthread_mutex_unlock(&G.big);
    if (!shown) fprintf(o, "(sin páginas asignadas ni copias residentes desde gpn %lu)\n", (unsigned long)from);
}
static void cmd_allocs(FILE *o) {
    fprintf(o, "== Asignaciones alojadas en el nodo %d (tramos de su segmento) =======================\n", G.self);
    fprintf(o, "ID(hex)   ETIQUETA     CREADOR(nodo:pid)  TRAMO(gpn..gpn)        PÁGS  ORDEN(págs de la asignación)  TOTAL\n");
    pthread_mutex_lock(&G.big); int cnt = 0;
    for (uint32_t i = 0; i < G.cfg.max_allocs; i++) {
        alloc_entry_t *e = &G.allocs[i]; if (!e->npages) continue; cnt++;
        fprintf(o, "%08x  %-11s  %4u:%-12d  %-9lu..%-9lu  %-5u %-6u..%-6u              %u\n", e->alloc_id, e->tag, e->owner_node, e->owner_pid,
                (unsigned long)e->start_gpn, (unsigned long)(e->start_gpn + e->npages - 1), e->npages, e->first_seq, e->first_seq + e->npages - 1, e->total_pages);
    }
    pthread_mutex_unlock(&G.big);
    if (!cnt) fprintf(o, "(sin asignaciones en este nodo)\n");
}

/* resumen: una fila para el panel del monitor (dsmctl panel) y luego una línea "A ..." por cada tramo alojado aquí */
static void cmd_resumen(FILE *o) {
    static char prog[32]; if (!prog[0]) { FILE *f = fopen("/proc/self/comm", "r"); if (!f || !fgets(prog, sizeof prog, f)) strcpy(prog, "?"); if (f) fclose(f); prog[strcspn(prog, "\n")] = 0; }
    dsm_stats_t s; dsm_get_stats(&s); int on = 0;
    for (uint32_t i = 0; i < G.cfg.n_nodes; i++) if ((int)i != G.self && peer_state((int)i) == ND_ONLINE) on++;
    double mib = G.P / 1048576.0;
    fprintf(o, "R %d %s %d %d/%u %.1f %.1f %u %lu %lu %lu %lu %lu %u\n", G.self, prog, (int)getpid(), on, G.cfg.n_nodes - 1,
            s.pages_home_alloc * mib, (s.pages_home_alloc + s.pages_home_free) * mib, s.pages_resident,
            s.read_faults + s.write_faults, s.pages_sent, s.pages_recv, s.fault_lat_us_avg, s.timeouts, s.uptime_s);
    pthread_mutex_lock(&G.big);
    for (uint32_t i = 0; i < G.cfg.max_allocs; i++) { alloc_entry_t *e = &G.allocs[i]; if (!e->npages) continue;
        fprintf(o, "A %d %s %u %d %u %u %u\n", G.self, e->tag[0] ? e->tag : "-", e->owner_node, e->owner_pid, e->npages, e->total_pages, e->first_seq); }
    pthread_mutex_unlock(&G.big);
}

void ctl_run(const char *line, FILE *o) {
    if (!strncmp(line, "nodes", 5)) cmd_nodes(o);
    else if (!strncmp(line, "stats", 5)) cmd_stats(o);
    else if (!strncmp(line, "allocs", 6)) cmd_allocs(o);
    else if (!strncmp(line, "pages", 5)) { unsigned long f = 0, c = 64; sscanf(line + 5, "%lu %lu", &f, &c); cmd_pages(o, f, c); }
    else if (!strncmp(line, "resumen", 7)) cmd_resumen(o);
    else if (!strncmp(line, "ping", 4)) fprintf(o, "pong nodo %d\n", G.self);
    else fprintf(o, "comando desconocido: %s\n(comandos: nodes, stats, pages [gpn [n]], allocs, resumen, ping)\n", line);
}

/* consulta el canal de control del nodo 'node' (también el propio) y copia la respuesta a 'out' */
int ctl_query(int node, const char *cmd, FILE *out) {
    if (node < 0 || node >= (int)G.cfg.n_nodes) return -1;
    int fd = net_connect(G.cfg.nodes[node].ip4, cfg_port(&G.cfg, 2, node), 800); if (fd < 0) return -1;
    struct timeval tv = {3, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char line[300]; snprintf(line, sizeof line, "%s\n", cmd); send(fd, line, strlen(line), MSG_NOSIGNAL);
    char *all = NULL; size_t len = 0, cap = 0; char buf[4096]; ssize_t n;
    while ((n = recv(fd, buf, sizeof buf, 0)) > 0) { if (len + n + 1 > cap) { cap = (len + n + 1) * 2; all = realloc(all, cap); } memcpy(all + len, buf, n); len += n; all[len] = 0;
        if (len >= 2 && !strcmp(all + len - 2, ".\n")) break; }
    close(fd); if (!all) return -1;
    if (len >= 2 && !strcmp(all + len - 2, ".\n")) all[len - 2] = 0;
    fputs(all, out); free(all); return 0;
}

static void *ctl_conn(void *arg) {
    int fd = (int)(intptr_t)arg;
    struct timeval tv = {2, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char line[256]; ssize_t n = recv(fd, line, sizeof line - 1, 0);
    if (n > 0) {
        line[n] = 0; char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        char *mem; size_t ml; FILE *o = open_memstream(&mem, &ml);
        ctl_run(line, o); fprintf(o, ".\n"); fclose(o);
        size_t off = 0; while (off < ml) { ssize_t w = send(fd, mem + off, ml - off, MSG_NOSIGNAL); if (w <= 0) break; off += w; }
        free(mem);
    }
    close(fd); return NULL;
}
static void *ctl_thread(void *arg) {
    (void)arg;
    while (G.running) {
        struct pollfd p = {G.lfd_ctl, POLLIN, 0}; if (poll(&p, 1, 200) <= 0) continue;
        int fd = accept(G.lfd_ctl, NULL, NULL); if (fd < 0) continue;
        pthread_t t; if (pthread_create(&t, NULL, ctl_conn, (void *)(intptr_t)fd) == 0) pthread_detach(t); else close(fd);
    }
    close(G.lfd_ctl); return NULL;
}
int ctl_start(void) {
    G.lfd_ctl = socket(AF_INET, SOCK_STREAM, 0); int one = 1; setsockopt(G.lfd_ctl, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(cfg_port(&G.cfg, 2, G.self))}; inet_pton(AF_INET, G.cfg.bind_addr, &a.sin_addr);
    if (bind(G.lfd_ctl, (struct sockaddr *)&a, sizeof a) || listen(G.lfd_ctl, 16)) { LOG(0, "ctl: no se puede escuchar: %s", strerror(errno)); return -1; }
    return pthread_create(&ctl_t, NULL, ctl_thread, NULL);
}
