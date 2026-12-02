# DSM — Memoria Compartida Distribuida en espacio de usuario (IC-6600, ITCR)

Versión final (informe en `docs/informe_final.pdf`). C11 sobre Linux x86-64; `mmap`, `mprotect`, SIGSEGV (`sigaction`), sockets TCP, pthreads,
semáforos POSIX. Coherencia MSI con directorio en el nodo "hogar" de cada página.

**Guía paso a paso para el laboratorio: [INSTALACION.md](INSTALACION.md) y el script `./lab.sh`.**

## Compilar y probar
    make              # libdsm.a, tools/dsmctl y todas las aplicaciones
    make test         # run2.sh (E2) + run3.sh (E3): 2 y 4 nodos en loopback, ≈4 min
    sh test/run3.sh   # pruebas del Prototipo 2 y de la revisión final (salida de referencia: docs/test3-output.txt)

## Ejecutar (una terminal por nodo; en el laboratorio, una computadora por nodo)
Edite `lab.conf` (mismo archivo en todas las computadoras): IP reales en `[nodes]`, `port_base = 28200` (rango de la pareja).
    ./apps/mm       lab.conf 0 1024 2        # nodo 0   (nodo, N, hilos)      → multiplicación de matrices
    ./apps/mm       lab.conf 1 1024 2        # nodo 1   (en otra computadora)
    ./apps/sortdsm  lab.conf K 20000000 2    # ordenamiento paralelo de 20 M enteros
    ./apps/filestore lab.conf 0 video.mp4    # guarda un archivo grande; el nodo 1: filestore lab.conf 1 video.mp4 copia.mp4
Con `node_id = -1` (en lugar del número) el nodo se deduce comparando sus IP locales con la lista de `[nodes]`.

Antes del demo, en cada computadora del laboratorio:
1. `make` y `make test` (verifica la máquina en loopback).
2. `hostname -I` para anotar la IP; poner todas en `[nodes]` de `lab.conf` y copiar el **mismo** archivo a todas
   (si difiere, el nodo se rechaza por CRC32 y el log lo dice).
3. Los puertos 28200–28231 (TCP) deben estar abiertos entre las máquinas (`sudo ufw status`; si está activo:
   `sudo ufw allow 28200:28231/tcp`). Prueba rápida: `./apps/t_basic lab.conf 0` y `./apps/t_basic lab.conf 1`.
4. `./tools/dsmctl -c lab.conf all nodes` debe mostrar todos los nodos ONLINE.
5. `[nodes]` debe listar **exactamente** las computadoras que van a participar: `mm`, `sortdsm` y `filestore` esperan
   (hasta 60 s) a todos los nodos de la lista y usan barreras con ese número de participantes.

## Consultas (desde cualquier nodo; texto o HTML)
    ./tools/dsmctl -c lab.conf -n 0 nodes|stats|allocs|pages [gpn [n]]|ping     # un nodo
    ./tools/dsmctl -c lab.conf all stats                                        # todos los nodos de la configuración
Con `http_enable = 1`: `http://127.0.0.1:<port_base + 3*max_nodes + nodo>/` (este nodo), `/global` (todo el sistema),
`/node/N`. Con varios nodos en la misma máquina cada uno usa su propio puerto.

## Estructura
    include/dsm.h        API pública              src/pager.c    SIGSEGV, pager, MSI, writeback, caída de nodos
    include/dsm_types.h  mensajes y estructuras  src/network.c  TCP, mensajes, RPC
    src/config.c         dsm.conf y CRC32         src/member.c   HELLO, heartbeat, estados de nodos
    src/dsm.c            init, alloc/free/find    src/sync.c     candados y barreras globales
    src/ctl.c, http.c    dsmctl y página HTML     tools/dsmctl.c consulta de nodos
    apps/                mm, sortdsm, filestore (aplicaciones de validación); t_* (pruebas de funciones; t_review: regresión de la revisión final)
    test/                configuraciones y scripts de prueba     docs/   documentos de entrega

## API (include/dsm.h)
`dsm_init`, `dsm_finalize`, `dsm_wait_nodes`, `dsm_alloc`, `dsm_alloc_ex` (ubicación: local, nodo fijo, más libre; si
ningún segmento basta la asignación se reparte entre nodos contiguos), `dsm_free`, `dsm_find`, `dsm_read`, `dsm_write`,
`dsm_lock`, `dsm_unlock`, `dsm_barrier`, `dsm_node_info`, `dsm_get_stats`, `dsm_errno`, `dsm_strerror`.

## Limitaciones conocidas
Sin reemplazo de páginas (`cache_pages` reservado); sin replicación (extra): los datos que solo existen en un nodo
que cae se marcan perdidos (`DSM_E_LOST`); un nodo no puede reingresar con sus datos tras una caída (se reinicia el
sistema); arquitecturas x86-64 y ARM64 (aarch64; probado en una VM Linux en Apple Silicon). Las llamadas al sistema sobre memoria DSM inválida (`read(fd, p, n)`) devuelven `EFAULT`:
use un búfer local con `dsm_read`/`dsm_write`. Mediciones hechas en loopback con 2 vCPU; las de red real se toman en el laboratorio.
