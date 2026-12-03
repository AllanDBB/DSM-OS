#!/bin/sh
# lab.sh — ayuda para correr el DSM en las computadoras del laboratorio (modelo monitor).
#
#   Una computadora es el MONITOR (nodo 0): ahí se corren las aplicaciones, con varios hilos.
#   Las demás son NODOS DE MEMORIA: solo aportan su memoria, se encienden una vez y quedan encendidas.
#
#   ./lab.sh preparar            compila, revisa dependencias, firewall y lab.conf (en CADA computadora)
#   ./lab.sh id                  número de nodo de esta computadora (según su IP y [nodes] de lab.conf)
#
#   EN CADA NODO DE MEMORIA (todas menos la 0):
#   ./lab.sh memoria             enciende el nodo de memoria y lo deja corriendo (Ctrl+C para apagarlo)
#
#   EN EL MONITOR (nodo 0):
#   ./lab.sh panel [seg]         panel en vivo: todos los nodos, su memoria, tráfico y lo guardado (Ctrl+C sale)
#   ./lab.sh mm [N] [hilos]      multiplicación de matrices (por defecto N=1024, 4 hilos)
#   ./lab.sh sort [N] [hilos]    ordenamiento paralelo (por defecto 20 000 000 enteros, 4 hilos)
#   ./lab.sh guardar ARCHIVO [nombre]   guarda un archivo (p. ej. un video) en la memoria de los nodos
#   ./lab.sh leer NOMBRE [salida]       lo lee de vuelta por la red, verifica CRC32 y lo escribe en salida
#   ./lab.sh borrar NOMBRE              libera su memoria
#
#   CONSULTAS (desde cualquier computadora):
#   ./lab.sh nodos               estado de los nodos visto por cada uno
#   ./lab.sh ctl stats|pages|allocs     detalle de cada nodo
#   ./lab.sh web                 direcciones de las páginas HTML de los nodos (se abren desde el monitor)
#
# Otro archivo de configuración: CONF=otro.conf ./lab.sh ...      Forzar el número de nodo: NODO=3 ./lab.sh memoria
set -u
cd "$(dirname "$0")" || exit 1
CONF=${CONF:-lab.conf}

die() { echo "ERROR: $*" >&2; exit 1; }
key() { awk -F= -v k="$1" '/^\[/{exit} {sub(/#.*/,""); gsub(/[ \t]/,"")} $1==k{print $2}' "$CONF"; }
nodes() { awk '/^\[nodes\]/{f=1;next} /^\[/{f=0} f{sub(/#.*/,""); gsub(/[ \t]/,""); if ($0 ~ /^[0-9]+=/) {split($0,a,"="); print a[1], a[2]}}' "$CONF"; }
myips() { { hostname -I 2>/dev/null; ip -4 -o addr show 2>/dev/null | awk '{print $4}' | cut -d/ -f1; } | tr ' ' '\n' | grep -v '^$' | sort -u; }
resolve() { case "$1" in *[!0-9.]*) getent ahostsv4 "$1" 2>/dev/null | awk 'NR==1{print $1}' ;; *) echo "$1" ;; esac; }

node_id() {
    [ -f "$CONF" ] || die "no existe $CONF"
    if [ -n "${NODO:-}" ]; then echo "$NODO"; return 0; fi
    mine=$(myips); found=""; n=0
    while read -r id host; do
        ip=$(resolve "$host")
        if echo "$mine" | grep -qx "$ip"; then found="$found $id"; n=$((n+1)); fi
    done <<EOF
$(nodes)
EOF
    [ "$n" -eq 1 ] && { echo $found; return 0; }
    [ "$n" -eq 0 ] && die "la IP de esta computadora ($(echo $mine | tr '\n' ' ')) no está en [nodes] de $CONF (o fuerce el número: NODO=<n> ./lab.sh ...)"
    die "esta computadora aparece varias veces en [nodes] ($found); use el número a mano: ./apps/... $CONF <nodo>"
}

PORT_BASE=$(key port_base); MAX_NODES=$(key max_nodes)
PORT_BASE=${PORT_BASE:-28200}; MAX_NODES=${MAX_NODES:-8}
PORT_END=$((PORT_BASE + 5 * MAX_NODES - 1))      # datos, heartbeat, control, http (y uno de reserva)

monitor_only() { id=$(node_id) || exit 1
    [ "$id" -eq 0 ] || die "las aplicaciones se corren solo en el MONITOR (nodo 0). Esta computadora es el nodo $id: aquí corra './lab.sh memoria'"; }

cmd=${1:-ayuda}; [ $# -gt 0 ] && shift
case "$cmd" in
preparar)
    echo "== 1. Sistema"
    [ "$(uname -s)" = Linux ] || die "esto debe correr en Linux (macOS no sirve; use una VM Linux con red en modo bridged)"
    echo "   $(uname -sm), $(nproc) núcleos"
    echo "== 2. Compilador"
    if ! command -v gcc >/dev/null || ! command -v make >/dev/null; then
        echo "   falta gcc/make: instalando build-essential (pide contraseña)"
        sudo apt-get install -y build-essential || die "no se pudo instalar gcc/make; pida ayuda al encargado del laboratorio"
    fi
    echo "   $(gcc --version | head -1)"
    echo "== 3. Compilación"
    make -s >/tmp/dsm_make.log 2>&1 || { cat /tmp/dsm_make.log; die "falló la compilación"; }
    [ -x apps/mm ] && [ -x apps/memnode ] && [ -x tools/dsmctl ] || die "no se generaron los programas"
    echo "   OK (libdsm.a, tools/dsmctl, apps/)"
    echo "== 4. Red"
    echo "   IP de esta computadora: $(myips | grep -v '^127\.' | tr '\n' ' ')"
    echo "== 5. $CONF"
    [ -f "$CONF" ] || die "no existe $CONF"
    total=$(nodes | wc -l); echo "   $total nodos en [nodes]:"
    nodes | while read -r id host; do echo "     $id = $host"; done
    if nodes | grep -q '192\.168\.1\.10[1-6]'; then
        echo "   AVISO: [nodes] todavía tiene las IP de ejemplo (192.168.1.10x). Ponga las IP reales."
    fi
    if id=$(node_id 2>/tmp/dsm_id.err); then
        if [ "$id" -eq 0 ]; then echo "   Esta computadora es el NODO 0: el MONITOR"; else echo "   Esta computadora es el NODO $id: nodo de MEMORIA"; fi
    else echo "   AVISO: $(cat /tmp/dsm_id.err)"; fi
    echo "   Huella de $CONF: $(md5sum "$CONF" | cut -c1-8)   <- debe ser IGUAL en todas las computadoras"
    echo "== 6. Firewall (puertos TCP $PORT_BASE-$PORT_END)"
    if command -v ufw >/dev/null; then
        st=$(sudo -n ufw status 2>/dev/null || true)
        if echo "$st" | grep -q "Status: active\|Estado: activo"; then
            sudo ufw allow "$PORT_BASE:$PORT_END/tcp" && echo "   abiertos en ufw" || echo "   AVISO: no se pudo abrir el firewall (necesita sudo)"
        elif [ -n "$st" ]; then echo "   ufw inactivo: nada que hacer"
        else echo "   no se pudo leer ufw sin contraseña; si está activo: sudo ufw allow $PORT_BASE:$PORT_END/tcp"; fi
    else echo "   ufw no instalado: nada que hacer"; fi
    echo
    echo "Listo. Siguiente: en los nodos de memoria './lab.sh memoria'; en el monitor './lab.sh panel' y luego './lab.sh mm'."
    ;;
id) node_id ;;
memoria) id=$(node_id) || exit 1
    [ "$id" -ne 0 ] || die "esta computadora es el MONITOR (nodo 0): aquí se corren las aplicaciones ('./lab.sh mm', './lab.sh panel'...)"
    exec ./apps/memnode "$CONF" "$id" ;;
mm) monitor_only; exec ./apps/mm "$CONF" 0 "${1:-1024}" "${2:-4}" ;;
sort) monitor_only; exec ./apps/sortdsm "$CONF" 0 "${1:-20000000}" "${2:-4}" ;;
guardar) monitor_only; [ $# -ge 1 ] && [ -f "$1" ] || die "uso: ./lab.sh guardar <archivo existente> [nombre]"
    exec ./apps/filestore "$CONF" 0 guardar "$@" ;;
leer) monitor_only; [ $# -ge 1 ] || die "uso: ./lab.sh leer <nombre> [salida]"
    exec ./apps/filestore "$CONF" 0 leer "$@" ;;
borrar) monitor_only; [ $# -ge 1 ] || die "uso: ./lab.sh borrar <nombre>"
    exec ./apps/filestore "$CONF" 0 borrar "$1" ;;
panel) exec ./tools/dsmctl -c "$CONF" panel "${1:-2}" ;;
nodos) exec ./tools/dsmctl -c "$CONF" all nodes ;;
ctl) exec ./tools/dsmctl -c "$CONF" all "$@" ;;
web) H=$((PORT_BASE + 3 * MAX_NODES))
    echo "Páginas HTML (ábralas en el navegador del monitor; requieren http_enable = 1 y http_bind = 0.0.0.0):"
    nodes | while read -r i host; do echo "   nodo $i:  http://$(resolve "$host"):$((H + i))/        todo el sistema: http://$(resolve "$host"):$((H + i))/global"; done
    echo "(la del nodo 0 solo responde mientras corre una aplicación; las de los nodos de memoria siempre)" ;;
*) awk 'NR==1{next} /^#/{sub(/^# ?/,""); print; next} {exit}' "$0" ;;
esac
