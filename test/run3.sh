#!/bin/sh
# Pruebas de integración del Prototipo 2 (Entregable 3). Todo en esta máquina (loopback); no ejecutar en paralelo con run2.sh.
# Uso: sh test/run3.sh          (salida completa en la terminal; "TODAS LAS PRUEBAS PASARON" al final si todo va bien)
cd "$(dirname "$0")/.." || exit 1
CONF2=test/test.conf; APPS2=test/apps.conf; APPS4=test/apps4.conf; FAIL=0
ok()  { echo "  [ OK ] $1"; }
bad() { echo "  [FALLA] $1"; FAIL=1; }
chk() { if grep -q "$2" "$3"; then ok "$1"; else bad "$1"; fi; }
cleanup() { pkill -f "apps/(t_e3|t_fail|t_review|mm|sortdsm|filestore|memnode)" 2>/dev/null; }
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

echo "== 3. Modelo monitor: 3 nodos de memoria persistentes (memnode) y el monitor (nodo 0) corre las aplicaciones"
for n in 1 2 3; do ./apps/memnode $APPS4 $n >/tmp/dsm3_mem$n.log 2>&1 & done
sleep 1
echo "--- 3a. mm 512x512 con 4 hilos en el monitor; A, B y C viven en los nodos de memoria"
./apps/mm $APPS4 0 512 4 >/tmp/dsm3_m.log 2>&1
grep -h "en el nodo\|PASS\|FAIL" /tmp/dsm3_m.log; chk "mm: resultado exacto" "^PASS mm" /tmp/dsm3_m.log
chk "mm: datos en los nodos de memoria 1, 2 y 3" "mm.C .* en el nodo 3" /tmp/dsm3_m.log
echo "--- 3b. sortdsm 6 M enteros con 4 hilos; panel y página web mientras corre"
./apps/sortdsm $APPS4 0 6000000 4 >/tmp/dsm3_s.log 2>&1 & P0=$!
sleep 1
./tools/dsmctl -c $APPS4 panel 0 >/tmp/dsm3_panel.log 2>&1; head -12 /tmp/dsm3_panel.log
chk "panel: ve al monitor corriendo sortdsm" "sortdsm" /tmp/dsm3_panel.log
chk "panel: ve a los nodos de memoria" "memnode" /tmp/dsm3_panel.log
chk "panel: lista los datos guardados" "sort.X" /tmp/dsm3_panel.log
curl -s --noproxy '*' http://127.0.0.1:28213/global > /tmp/dsm3_http.html 2>/dev/null
chk "página web de un nodo de memoria muestra todo el sistema" "Nodo 0 — estad" /tmp/dsm3_http.html
wait $P0; grep -h "PASS\|FAIL" /tmp/dsm3_s.log; chk "sortdsm: ordenado, misma suma y XOR" "^PASS sortdsm" /tmp/dsm3_s.log
echo "--- 3c. Archivo de 40 MB: se guarda, el monitor termina, y otro proceso lo lee después (persistencia)"
head -c 40000000 /dev/urandom > /tmp/dsm3_big.bin
./apps/filestore $APPS4 0 guardar /tmp/dsm3_big.bin video >/tmp/dsm3_fs0.log 2>&1
./apps/filestore $APPS4 0 leer video /tmp/dsm3_big.out >/tmp/dsm3_fs1.log 2>&1
grep -h "PASS\|FAIL" /tmp/dsm3_fs0.log /tmp/dsm3_fs1.log; chk "lectura posterior con CRC32 correcto" "^PASS leído" /tmp/dsm3_fs1.log
if cmp -s /tmp/dsm3_big.bin /tmp/dsm3_big.out; then ok "el archivo leído es idéntico (cmp)"; else bad "el archivo leído difiere"; fi
./apps/filestore $APPS4 0 borrar video >/tmp/dsm3_fs2.log 2>&1; chk "borrar libera los bloques" "^PASS borrado" /tmp/dsm3_fs2.log
rm -f /tmp/dsm3_big.bin /tmp/dsm3_big.out
echo "--- 3d. El monitor muere con kill -9 a mitad de un ordenamiento; los nodos de memoria limpian y siguen"
./apps/sortdsm $APPS4 0 8000000 1 >/tmp/dsm3_k.log 2>&1 & P0=$!; sleep 1; kill -9 $P0; wait $P0 2>/dev/null; sleep 6
chk "los nodos de memoria liberan lo del monitor caído" "cayó sin despedirse" /tmp/dsm3_mem1.log
./apps/mm $APPS4 0 300 4 >/tmp/dsm3_m2.log 2>&1; chk "un monitor nuevo trabaja normal" "^PASS mm" /tmp/dsm3_m2.log
echo "--- 3e. Un nodo de memoria apagado: el monitor sigue con los que hay"
pkill -INT -f "apps/memnode $APPS4 3"; sleep 1
./apps/mm $APPS4 0 300 4 >/tmp/dsm3_m3.log 2>&1; grep -h "AVISO\|PASS\|FAIL" /tmp/dsm3_m3.log
chk "aviso del nodo que falta" "nodo 3 no está en línea" /tmp/dsm3_m3.log; chk "resultado exacto con 2 nodos de memoria" "^PASS mm" /tmp/dsm3_m3.log
pkill -INT -f "apps/memnode $APPS4"; sleep 1
echo "--- 3f. Dos computadoras (monitor + 1 nodo de memoria)"
./apps/memnode $APPS2 1 >/tmp/dsm3_mem2pc.log 2>&1 & PM=$!; sleep 1
./apps/mm $APPS2 0 512 2 >/tmp/dsm3_m2pc.log 2>&1; grep -h "PASS\|FAIL" /tmp/dsm3_m2pc.log; chk "mm con 2 computadoras" "^PASS mm" /tmp/dsm3_m2pc.log
kill -INT $PM; wait $PM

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
