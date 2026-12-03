# Guía de instalación y demo — DSM en varias computadoras

Todo corre en **Linux** (x86-64 o ARM64). macOS no sirve directo: en una Mac use una VM Linux con red en modo
**bridged** (UTM: Network → Bridged). El script `lab.sh` hace casi todo; abajo están los pasos.

---

## Hoy (en casa)

- [ ] Copiar `dsm-final.tar.gz` a una **USB** (es lo único que hay que llevar).
- [ ] Si hay una máquina Linux a mano: `tar xzf dsm-final.tar.gz && cd dsm && ./lab.sh preparar` para confirmar que compila.
- [ ] Decidir quién va a ser el nodo 0 (el que guarda el archivo en la demo de `archivo`).
- [ ] Llevar un archivo grande para la demo (un video de 50–200 MB).

---

## Mañana en el laboratorio

### 1. En CADA computadora (6 veces)

```
tar xzf dsm-final.tar.gz
cd dsm
hostname -I          # anotar la IP
```

Anotar las IP en una hoja, así:

| Nodo | Computadora | IP |
|------|-------------|----|
| 0 |  |  |
| 1 |  |  |
| 2 |  |  |
| 3 |  |  |
| 4 |  |  |
| 5 |  |  |

### 2. Llenar `lab.conf` (UNA sola vez)

En **una** computadora, abrir `lab.conf` (`nano lab.conf`) y en `[nodes]` poner las IP reales:

```
[nodes]
0 = 10.0.0.21
1 = 10.0.0.22
2 = 10.0.0.23
3 = 10.0.0.24
4 = 10.0.0.25
5 = 10.0.0.26
```

- Solo las computadoras que van a participar. Si son 5, borrar la línea `5 = ...`.
- Números del 0 en adelante, sin saltarse ninguno.

Copiar **ese mismo** `lab.conf` a la carpeta `dsm` de las demás (USB). No editarlo a mano en cada una.

### 3. Preparar cada computadora

```
./lab.sh preparar
```

Compila, revisa el firewall y dice **"Esta computadora es el NODO n"**. Revisar dos cosas en las 6:

- que cada una diga un número distinto;
- que la **huella de lab.conf** sea la misma en todas (si una difiere, copiar de nuevo el archivo).

### 4. Prueba de conexión (2 computadoras)

En el nodo 0 y en el nodo 1, casi al mismo tiempo:

```
./lab.sh basic
```

Ambas deben terminar con `PASS`. Si esto funciona, la red está bien.

### 5. Demo con las 6

Arrancar el mismo comando en las 6 computadoras (hay **5 min** para arrancarlas todas):

```
./lab.sh mm            # multiplicación de matrices 1024x1024
./lab.sh sort          # ordenamiento paralelo de 20 millones de enteros
```

Archivo grande repartido en la memoria de todos:

```
./lab.sh archivo video.mp4     # en el nodo 0
./lab.sh archivo               # en los nodos 1 a 5 (cada uno lo lee por la red y escribe copia_nodoN.bin)
```

Mientras corren, en cualquier computadora:

```
./lab.sh nodos                 # los 6 deben salir ONLINE
./lab.sh ctl stats             # fallas de página, páginas enviadas/recibidas, latencia
./lab.sh ctl pages             # tabla de páginas de todos los nodos
./lab.sh ctl allocs            # qué proceso tiene qué memoria
./lab.sh web                   # dirección de la página HTML (abrir en el navegador de esa computadora)
```

Demo de caída de un nodo: mientras corre `./lab.sh sort`, cerrar una terminal (Ctrl+C o cerrarla).
Los demás lo marcan **DOWN** en unos 5 s (`./lab.sh nodos`) y la app termina con error en todos (es lo esperado: sin replicación, esos datos se pierden).

---

## Si algo falla

| Síntoma | Causa probable | Qué hacer |
|---|---|---|
| `no está en [nodes]` | la IP de esa computadora no está en `lab.conf` | revisar `hostname -I`; o forzar: `NODO=3 ./lab.sh mm` |
| `no se conectaron todos los nodos` | alguna no arrancó a tiempo o no se ve en la red | arrancar las 6 en menos de 60 s; revisar firewall |
| un nodo se queda en `JOINING` u `OFFLINE` | firewall o IP equivocada | `sudo ufw allow 28200:28239/tcp`; probar `ping <ip>` |
| `se rechaza al nodo N ... crc` | `lab.conf` distinto en esa computadora | copiar de nuevo el mismo archivo (comparar huella) |
| `no se puede escuchar ... Address already in use` | quedó un programa viejo corriendo | `pkill -f apps/` y volver a intentar |
| `DSM: acceso a memoria compartida fallido` | un nodo se cayó a media ejecución | volver a correr en todas |
| `falta gcc/make` y no hay sudo | la máquina no tiene compilador | compilar en otra Linux igual y copiar la carpeta `dsm` |

---

## Detalles útiles

- Puertos usados: TCP 28200–28239 (rango asignado: 28200–28299).
- `make test` corre todas las pruebas automáticas en una sola máquina (~5 min).
- Programa propio con la API: `gcc -O2 -Iinclude mi_programa.c libdsm.a -lpthread -o mi_programa`.
- Más detalle: `README.md` y `docs/informe_final.pdf`.
