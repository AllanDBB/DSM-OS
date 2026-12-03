# DSM — Memoria Compartida Distribuida en espacio de usuario (IC-6600, ITCR)

Versión final (informe en `docs/informe_final.pdf`). C11 sobre Linux x86-64; `mmap`, `mprotect`, SIGSEGV (`sigaction`), sockets TCP, pthreads,
semáforos POSIX. Coherencia MSI con directorio en el nodo "hogar" de cada página.

**Guía paso a paso para el laboratorio: [INSTALACION.md](INSTALACION.md) y el script `./lab.sh`.**

## Compilar y probar
    make              # libdsm.a, tools/dsmctl y todas las aplicaciones
    make test         # run2.sh (E2) + run3.sh (E3): 2 y 4 nodos en loopback, ≈4 min
    sh test/run3.sh   # pruebas del Prototipo 2 y de la revisión final (salida de referencia: docs/test3-output.txt)

## Ejecutar (modelo monitor)
Una computadora es el **monitor** (nodo 0) y ejecuta las aplicaciones con varios hilos; las demás corren `memnode`,
quedan encendidas y solo aportan memoria (son el hogar de las páginas de su segmento). Las aplicaciones reservan sus
datos en los segmentos de los nodos de memoria, así que cada acceso es una falla de página resuelta por la red (MSI).
Edite `lab.conf` (mismo archivo en todas): IP reales en `[nodes]`, `port_base = 28200`.

    ./apps/memnode  lab.conf K               # en cada nodo de memoria K = 1, 2, ...  (o: ./lab.sh memoria)
    ./tools/dsmctl -c lab.conf panel         # en el monitor: panel en vivo de todos los nodos (./lab.sh panel)
    ./apps/mm       lab.conf 0 1024 4        # en el monitor: matrices N=1024 con 4 hilos      (./lab.sh mm)
    ./apps/sortdsm  lab.conf 0 20000000 4    # ordenamiento de 20 M enteros con 4 hilos         (./lab.sh sort)
    ./apps/filestore lab.conf 0 guardar video.mp4 | leer video.mp4 copia.mp4 | borrar video.mp4

Con `app_nodes = 5` y la línea `0-4 = IP_del_monitor` en lab.conf, se pueden correr hasta cinco aplicaciones a la
vez, cada una en su terminal (`lab.sh` toma el primer número libre). Las apps muestran su entrada y su salida
(esquinas de A, B y C y `salida_mm/`; primeros y últimos números ordenados y `ordenado.txt`; tipo, bytes y CRC del
archivo). `./lab.sh datos` crea `numeros.txt` con los tamaños reales de los archivos del disco para `sort`.
El monitor espera hasta 10 s a todos los nodos de memoria; si falta alguno sigue con los que estén en línea. Lo
guardado con `filestore` queda en los nodos de memoria aunque el monitor termine (writeback al salir); si el proceso
del monitor muere sin despedirse, los nodos de memoria liberan sus asignaciones. Guía paso a paso: `PASOS.txt`.

## Consultas (desde cualquier nodo; texto o HTML)
    ./tools/dsmctl -c lab.conf panel [s]                                        # resumen de todos, cada s segundos
    ./tools/dsmctl -c lab.conf -n 0 nodes|stats|allocs|pages [gpn [n]]|resumen|ping   # un nodo
    ./tools/dsmctl -c lab.conf all stats                                        # todos los nodos de la configuración
Con `http_enable = 1`: `http://127.0.0.1:<port_base + 3*max_nodes + nodo>/` (este nodo), `/global` (todo el sistema),
`/node/N`. Con varios nodos en la misma máquina cada uno usa su propio puerto.

## Estructura
    include/dsm.h        API pública              src/pager.c    SIGSEGV, pager, MSI, writeback, caída de nodos
    include/dsm_types.h  mensajes y estructuras  src/network.c  TCP, mensajes, RPC
    src/config.c         dsm.conf y CRC32         src/member.c   HELLO, heartbeat, estados de nodos
    src/dsm.c            init, alloc/free/find    src/sync.c     candados y barreras globales
    src/ctl.c, http.c    dsmctl y página HTML     tools/dsmctl.c consulta de nodos
    apps/                memnode (nodo de memoria), mm, sortdsm, filestore (apps del monitor, monitor.h); t_* (pruebas)
    test/                configuraciones y scripts de prueba     docs/   documentos de entrega

## API (include/dsm.h)
`dsm_init`, `dsm_finalize`, `dsm_wait_nodes`, `dsm_alloc`, `dsm_alloc_ex` (ubicación: local, nodo fijo, más libre; si
ningún segmento basta la asignación se reparte entre nodos contiguos), `dsm_free`, `dsm_find`, `dsm_read`, `dsm_write`,
`dsm_lock`, `dsm_unlock`, `dsm_barrier`, `dsm_node_info`, `dsm_get_stats`, `dsm_errno`, `dsm_strerror`.

## Limitaciones conocidas
Sin reemplazo de páginas (`cache_pages` reservado); sin replicación (extra): los datos que solo existen en un nodo
que cae se marcan perdidos (`DSM_E_LOST`); un nodo de memoria no puede reingresar con sus datos tras una caída; arquitecturas x86-64 y ARM64 (aarch64; probado en una VM Linux en Apple Silicon). Las llamadas al sistema sobre memoria DSM inválida (`read(fd, p, n)`) devuelven `EFAULT`:
use un búfer local con `dsm_read`/`dsm_write`. Mediciones hechas en loopback con 2 vCPU; las de red real se toman en el laboratorio.
