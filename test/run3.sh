#!/bin/sh
# Pruebas de integración del Prototipo 2 (Entregable 3). Todo en esta máquina (loopback); no ejecutar en paralelo con run2.sh.
# Uso: sh test/run3.sh          (salida completa en la terminal; "TODAS LAS PRUEBAS PASARON" al final si todo va bien)
cd "$(dirname "$0")/.." || exit 1
CONF2=test/test.conf; APPS2=test/apps.conf; APPS4=test/apps4.conf; FAIL=0
ok()  { echo "  [ OK ] $1"; }
bad() { echo "  [FALLA] $1"; FAIL=1; }
chk() { if grep -q "$2" "$3"; then ok "$1"; else bad "$1"; fi; }
cleanup() { pkill -f "apps/(t_e3|t_fail|t_review|mm|sortdsm|filestore)" 2>/dev/null; }
trap cleanup EXIT

echo "== 1. Candados, barreras, dsm_find/dsm_free, asignación entre segmentos y writeback al salir (t_e3)"
./apps/t_e3 $CONF2 0 >/tmp/dsm3_e0.log 2>&1 & P0=$!; ./apps/t_e3 $CONF2 1 >/tmp/dsm3_e1.log 2>&1 & P1=$!; wait $P0; wait $P1
grep -h "OK\|PASS\|FAIL" /tmp/dsm3_e0.log /tmp/dsm3_e1.log | sort -u
chk "candado global y barrera" "candado global y barrera OK" /tmp/dsm3_e0.log
chk "dsm_find / dsm_free" "dsm_find/dsm_free OK" /tmp/dsm3_e0.log
chk "asignación de 3000 págs que cruza segmentos" "asignación que cruza segmentos OK" /tmp/dsm3_e1.log
chk "writeback al salir un nodo con páginas M" "writeback al salir OK" /tmp/dsm3_e0.log
chk "nodo 0 PASS" "^PASS nodo 0" /tmp/dsm3_e0.log; chk "nodo 1 PASS" "^PASS nodo 1" /tmp/dsm3_e1.log

echo "== 2. Caída (kill -9) de un nodo con una página M y un candado (t_fail)"
./apps/t_fail $CONF2 0 >/tmp/dsm3_f0.log 2>&1 & P0=$!; ./apps/t_fail $CONF2 1 >/tmp/dsm3_f1.log 2>&1 & P1=$!
for i in $(seq 1 100); do grep -q READY /tmp/dsm3_f1.log && break; sleep 0.2; done
kill -9 $P1; wait $P1 2>/dev/null; wait $P0
grep -h "nodo 0:\|PASS\|FAIL\|perdida\|liberado" /tmp/dsm3_f0.log
chk "página modificada en el nodo caído marcada perdida" "marcada como perdida" /tmp/dsm3_f0.log
chk "candado del nodo caído liberado" "candado del nodo caído liberado" /tmp/dsm3_f0.log
chk "barrera con nodo caído no completa" "^PASS nodo 0" /tmp/dsm3_f0.log

echo "== 3. Multiplicación de matrices 512x512 (mm), 2 nodos x 2 hilos"
./apps/mm $APPS2 0 512 2 >/tmp/dsm3_m0.log 2>&1 & P0=$!; ./apps/mm $APPS2 1 512 2 >/tmp/dsm3_m1.log 2>&1 & P1=$!; wait $P0; wait $P1
grep -h "PASS\|FAIL\|^nodo" /tmp/dsm3_m0.log /tmp/dsm3_m1.log; chk "resultado exacto" "^PASS mm" /tmp/dsm3_m0.log
echo "== 3b. Multiplicación de matrices 768x768, 4 nodos"
for n in 0 1 2 3; do ./apps/mm $APPS4 $n 768 1 >/tmp/dsm3_m4_$n.log 2>&1 & done; wait
grep -h "PASS\|FAIL" /tmp/dsm3_m4_0.log; chk "resultado exacto con 4 nodos" "^PASS mm" /tmp/dsm3_m4_0.log

echo "== 4. Ordenamiento paralelo de 8 M enteros (sortdsm), 2 nodos x 2 hilos"
./apps/sortdsm $APPS2 0 8000000 2 >/tmp/dsm3_s0.log 2>&1 & P0=$!; ./apps/sortdsm $APPS2 1 8000000 2 >/tmp/dsm3_s1.log 2>&1 & P1=$!
sleep 1.5
echo "--- dsmctl all allocs (durante la ejecución)"; ./tools/dsmctl -c $APPS2 all allocs 2>&1 | head -12
echo "--- página HTML del nodo 0 (puerto 28212) y vista global"
curl -s --noproxy '*' http://127.0.0.1:28212/global > /tmp/dsm3_http.html 2>/dev/null; sed 's/<[^>]*>//g' /tmp/dsm3_http.html | grep -m4 "Nodo . — \|Nodos"
chk "HTML global muestra a los dos nodos" "Nodo 1 — estad" /tmp/dsm3_http.html
wait $P0; wait $P1
grep -h "PASS\|FAIL\|^nodo" /tmp/dsm3_s0.log /tmp/dsm3_s1.log; chk "datos ordenados y conservados" "^PASS sortdsm" /tmp/dsm3_s0.log
echo "== 4b. Ordenamiento de 6 M enteros, 4 nodos"
for n in 0 1 2 3; do ./apps/sortdsm $APPS4 $n 6000000 1 >/tmp/dsm3_s4_$n.log 2>&1 & done; wait
grep -h "PASS\|FAIL" /tmp/dsm3_s4_0.log; chk "ordenamiento correcto con 4 nodos" "^PASS sortdsm" /tmp/dsm3_s4_0.log

echo "== 5. Archivo de 100 MB repartido entre dos nodos (filestore): guardar en nodo 0, leer y reescribir desde nodo 1"
head -c 100000000 /dev/urandom > /tmp/dsm3_big.bin
./apps/filestore $APPS2 0 /tmp/dsm3_big.bin >/tmp/dsm3_fs0.log 2>&1 & P0=$!; ./apps/filestore $APPS2 1 /tmp/dsm3_big.bin /tmp/dsm3_big.out >/tmp/dsm3_fs1.log 2>&1 & P1=$!; wait $P0; wait $P1
grep -h "PASS\|FAIL\|guardado" /tmp/dsm3_fs0.log /tmp/dsm3_fs1.log; chk "CRC32 coincide en el nodo 1" "^PASS nodo 1" /tmp/dsm3_fs1.log
if cmp -s /tmp/dsm3_big.bin /tmp/dsm3_big.out; then ok "el archivo reescrito es idéntico (cmp)"; else bad "el archivo reescrito difiere"; fi
rm -f /tmp/dsm3_big.bin /tmp/dsm3_big.out

echo "== 6. Regresión de la revisión final: hilos efímeros (reciclaje de ranuras), 1000 candados, 300 barreras (t_review)"
./apps/t_review $CONF2 0 >/tmp/dsm3_r0.log 2>&1 & P0=$!; ./apps/t_review $CONF2 1 >/tmp/dsm3_r1.log 2>&1 & P1=$!; wait $P0; wait $P1
grep -h "PASS\|FAIL" /tmp/dsm3_r0.log /tmp/dsm3_r1.log
chk "200 hilos efímeros con 4 ranuras" "200 hilos" /tmp/dsm3_r1.log; chk "1000 candados distintos" "1000 candados" /tmp/dsm3_r0.log
chk "300 rondas de barrera" "300 rondas" /tmp/dsm3_r1.log

echo "== 7. Validación de configuración (nodo faltante, max_msg pequeño)"
printf 'page_size=4096\nnode_mem=1M\nmax_nodes=4\nport_base=53300\n[nodes]\n0=127.0.0.1\n2=127.0.0.1\n' > /tmp/dsm3_bad1.conf
printf 'page_size=65536\nnode_mem=4M\nmax_nodes=4\nport_base=53300\n[nodes]\n0=127.0.0.1\n1=127.0.0.1\n' > /tmp/dsm3_bad2.conf
./apps/t_basic /tmp/dsm3_bad1.conf 0 >/tmp/dsm3_c1.log 2>&1; chk "se rechaza [nodes] con huecos" "falta el nodo 1" /tmp/dsm3_c1.log
./apps/t_basic /tmp/dsm3_bad2.conf 0 >/tmp/dsm3_c2.log 2>&1; chk "se rechaza max_msg menor que la página" "max_msg" /tmp/dsm3_c2.log

echo; if [ $FAIL = 0 ]; then echo "TODAS LAS PRUEBAS PASARON"; else echo "HAY PRUEBAS FALLIDAS"; fi
exit $FAIL
