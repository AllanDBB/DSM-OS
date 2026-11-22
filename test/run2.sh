#!/bin/sh
# Pruebas de integración del Prototipo 1: dos nodos en una misma máquina (loopback).
# Uso: make test      (o: sh test/run2.sh)
cd "$(dirname "$0")/.." || exit 1
CONF=test/test.conf; CTL="./tools/dsmctl -c $CONF"; FAIL=0
ok()   { echo "  [ OK ] $1"; }
bad()  { echo "  [FALLA] $1"; FAIL=1; }
chk()  { if grep -q "$2" "$3"; then ok "$1"; else bad "$1"; fi; }

echo "== 1. Coherencia MSI, asignación local y remota, dsm_read/dsm_write (t_basic)"
./apps/t_basic $CONF 0 5000 >/tmp/dsm_b0.log 2>&1 & P0=$!
./apps/t_basic $CONF 1 5000 >/tmp/dsm_b1.log 2>&1 & P1=$!
sleep 3
echo "--- dsmctl nodes (nodo 0)";  $CTL -n 0 nodes
echo "--- dsmctl stats (nodo 1)";  $CTL -n 1 stats
echo "--- dsmctl pages 0 4 (nodo 0)"; $CTL -n 0 pages 0 4
wait $P0; R0=$?; wait $P1; R1=$?
chk "nodo 0 terminó con PASS" "^PASS nodo 0" /tmp/dsm_b0.log
chk "nodo 1 terminó con PASS" "^PASS nodo 1" /tmp/dsm_b1.log
chk "coherencia local<->remota" "coherencia local<->remota OK" /tmp/dsm_b0.log
chk "asignación en segmento remoto" "asignación remota OK" /tmp/dsm_b0.log
chk "página sin asignar da error limpio en dsm_read" "error esperado" /tmp/dsm_b0.log

echo "== 2. Contador atómico: 2 nodos x 4 hilos x 10 M incrementos sobre la misma página (t_counter)"
./apps/t_counter $CONF 0 10000000 500 4 >/tmp/dsm_c0.log 2>&1 & P0=$!
./apps/t_counter $CONF 1 10000000 500 4 >/tmp/dsm_c1.log 2>&1 & P1=$!
wait $P0; wait $P1
grep -h "PASS\|FAIL" /tmp/dsm_c0.log /tmp/dsm_c1.log
chk "contador exacto en nodo 0" "^PASS nodo 0" /tmp/dsm_c0.log
chk "contador exacto en nodo 1" "^PASS nodo 1" /tmp/dsm_c1.log

echo "== 3. Rebote de página: 300 turnos por nodo (t_pingpong)"
./apps/t_pingpong $CONF 0 300 >/tmp/dsm_p0.log 2>&1 & P0=$!
./apps/t_pingpong $CONF 1 300 >/tmp/dsm_p1.log 2>&1 & P1=$!
wait $P0; wait $P1
grep -h "PASS\|FAIL" /tmp/dsm_p0.log /tmp/dsm_p1.log
chk "ping-pong correcto" "^PASS nodo 0" /tmp/dsm_p0.log

echo "== 4. Rechazo por configuración distinta (CRC32 en HELLO)"
sed 's/^hb_timeout_ms.*/hb_timeout_ms = 2500/' $CONF > /tmp/dsm_other.conf
./apps/t_basic $CONF 0 100 >/tmp/dsm_m0.log 2>&1 & P0=$!
./apps/t_basic /tmp/dsm_other.conf 1 100 >/tmp/dsm_m1.log 2>&1 & P1=$!
wait $P0; wait $P1
chk "el nodo 0 rechaza al nodo 1" "se rechaza al nodo 1: configuración incompatible" /tmp/dsm_m0.log
chk "los nodos no llegan a ONLINE" "no se conectó" /tmp/dsm_m0.log

echo "== 5. Detección de falla de un nodo (kill -9)"
./apps/t_basic $CONF 0 30000 >/tmp/dsm_f0.log 2>&1 & P0=$!
./apps/t_basic $CONF 1 30000 >/tmp/dsm_f1.log 2>&1 & P1=$!
sleep 5; kill -9 $P1; sleep 3
$CTL -n 0 nodes
chk "nodo 1 pasa a DOWN en el nodo 0" "nodo 1: SUSPECT -> DOWN" /tmp/dsm_f0.log
kill $P0 2>/dev/null; wait 2>/dev/null

echo; if [ $FAIL = 0 ]; then echo "TODAS LAS PRUEBAS PASARON"; else echo "HAY PRUEBAS FALLIDAS"; fi
exit $FAIL
