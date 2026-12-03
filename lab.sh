#!/bin/sh
# lab.sh — ayuda para correr el DSM en varias computadoras del laboratorio.
#
#   ./lab.sh preparar            compila, revisa dependencias, firewall y lab.conf (correr en CADA computadora)
#   ./lab.sh id                  número de nodo de esta computadora (según su IP y [nodes] de lab.conf)
#   ./lab.sh basic               prueba rápida de conexión (solo en los nodos 0 y 1)
#   ./lab.sh mm [N] [hilos]      multiplicación de matrices (en TODAS; por defecto N=1024, 2 hilos)
#   ./lab.sh sort [N] [hilos]    ordenamiento paralelo (en TODAS; por defecto 20 000 000 enteros, 2 hilos)
#   ./lab.sh archivo ARCHIVO     nodo 0: guarda ARCHIVO en la DSM
#   ./lab.sh archivo [SALIDA]    demás nodos: lo leen por la red, verifican CRC y lo escriben en SALIDA
#   ./lab.sh nodos               estado de todos los nodos (desde cualquiera)
#   ./lab.sh ctl stats|pages|allocs   consultas de todos los nodos
#   ./lab.sh web                 dirección de la página HTML de esta computadora
#
#   EJECUCIÓN DISTRIBUIDA (lanzar desde una sola computadora):
#   ./lab.sh nodo                en CADA computadora, una vez: queda esperando órdenes (Ctrl+C para salir)
#   ./lab.sh todos mm [N] [h]    desde CUALQUIER computadora (en otra terminal): arranca la app en todas a la vez
#   ./lab.sh todos sort [N] [h]  /  ./lab.sh todos archivo video.mp4  /  ./lab.sh todos basic
#
# Otro archivo de configuración: CONF=otro.conf ./lab.sh ...      Forzar el número de nodo: NODO=3 ./lab.sh mm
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
PORT_END=$((PORT_BASE + 5 * MAX_NODES - 1))      # datos, heartbeat, control, http y lanzador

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
    [ -x apps/mm ] && [ -x tools/dsmctl ] && [ -x tools/dsmlaunch ] || die "no se generaron los programas"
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
    if id=$(node_id 2>/tmp/dsm_id.err); then echo "   Esta computadora es el NODO $id"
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
    echo "Listo. Siguiente: './lab.sh basic' en los nodos 0 y 1, luego './lab.sh nodos'."
    ;;
id) node_id ;;
basic) id=$(node_id) || exit 1
    [ "$id" -le 1 ] || die "la prueba básica es solo para los nodos 0 y 1 (este es el $id)"
    exec ./apps/t_basic "$CONF" "$id" ;;
mm) id=$(node_id) || exit 1; exec ./apps/mm "$CONF" "$id" "${1:-1024}" "${2:-2}" ;;
sort) id=$(node_id) || exit 1; exec ./apps/sortdsm "$CONF" "$id" "${1:-20000000}" "${2:-2}" ;;
archivo) id=$(node_id) || exit 1
    if [ "$id" -eq 0 ]; then [ $# -ge 1 ] && [ -f "$1" ] || die "en el nodo 0: ./lab.sh archivo <archivo existente>"
        exec ./apps/filestore "$CONF" 0 "$1"
    else exec ./apps/filestore "$CONF" "$id" - "${1:-copia_nodo$id.bin}"; fi ;;
nodos) exec ./tools/dsmctl -c "$CONF" all nodes ;;
nodo) id=$(node_id) || exit 1; exec ./tools/dsmlaunch -c "$CONF" -n "$id" serve ;;
todos) [ $# -ge 1 ] || die "uso: ./lab.sh todos mm|sort|archivo|basic [argumentos]"
    exec ./tools/dsmlaunch -c "$CONF" all "$@" ;;
ctl) exec ./tools/dsmctl -c "$CONF" all "$@" ;;
web) id=$(node_id) || exit 1
    echo "Esta computadora:   http://127.0.0.1:$((PORT_BASE + 3 * MAX_NODES + id))/"
    echo "Todo el sistema:    http://127.0.0.1:$((PORT_BASE + 3 * MAX_NODES + id))/global"
    echo "(se abre en el navegador de ESTA computadora; requiere http_enable = 1 y un programa corriendo)" ;;
*) sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//' ;;
esac
