# DSM — Memoria Compartida Distribuida en espacio de usuario (IC-6600, ITCR)

Prototipo 2 (Entregable 3). C11 sobre Linux x86-64; `mmap`, `mprotect`, SIGSEGV (`sigaction`), sockets TCP, pthreads,
semáforos POSIX. Coherencia MSI con directorio en el nodo "hogar" de cada página.

## Compilar y probar
    make              # libdsm.a, tools/dsmctl y todas las aplicaciones
    make test         # run2.sh (E2) + run3.sh (E3): 2 y 4 nodos en loopback, ≈4 min
    sh test/run3.sh   # solo las pruebas del Prototipo 2 (salida de referencia: docs/test3-output.txt)

## Ejecutar (una terminal por nodo; en el laboratorio, una computadora por nodo)
Edite `lab.conf` (mismo archivo en todas las computadoras): IP reales en `[nodes]`, `port_base = 28200` (rango de la pareja).
    ./apps/mm       lab.conf 0 1024 2        # nodo 0   (nodo, N, hilos)      → multiplicación de matrices
    ./apps/mm       lab.conf 1 1024 2        # nodo 1   (en otra computadora)
    ./apps/sortdsm  lab.conf K 20000000 2    # ordenamiento paralelo de 20 M enteros
    ./apps/filestore lab.conf 0 video.mp4    # guarda un archivo grande; el nodo 1: filestore lab.conf 1 video.mp4 copia.mp4
Con `node_id = -1` (en lugar del número) el nodo se deduce comparando sus IP locales con la lista de `[nodes]`.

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
    apps/                mm, sortdsm, filestore (aplicaciones de validación); t_* (pruebas de funciones)
    test/                configuraciones y scripts de prueba     docs/   documentos de entrega

## API (include/dsm.h)
`dsm_init`, `dsm_finalize`, `dsm_wait_nodes`, `dsm_alloc`, `dsm_alloc_ex` (ubicación: local, nodo fijo, más libre; si
ningún segmento basta la asignación se reparte entre nodos contiguos), `dsm_free`, `dsm_find`, `dsm_read`, `dsm_write`,
`dsm_lock`, `dsm_unlock`, `dsm_barrier`, `dsm_node_info`, `dsm_get_stats`, `dsm_errno`, `dsm_strerror`.

## Limitaciones conocidas
Sin reemplazo de páginas (`cache_pages` reservado); sin replicación (extra): los datos que solo existen en un nodo
que cae se marcan perdidos (`DSM_E_LOST`); un nodo no puede reingresar con sus datos tras una caída (se reinicia el
sistema); solo x86-64. Mediciones hechas en loopback con 2 vCPU; las de red real se toman en el laboratorio.
