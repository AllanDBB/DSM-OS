# Guía de instalación y demo — DSM en varias computadoras

Todo corre en **Linux** (x86-64 o ARM64). macOS no sirve directo: en una Mac use una VM Linux con red en modo
**bridged** (UTM: Network → Bridged). El script `lab.sh` hace casi todo; abajo están los pasos.

---

## Hoy (en casa)

- [ ] Copiar `dsm-final.tar.gz` a una **USB** (es lo único que hay que llevar).
- [ ] Si hay una máquina Linux a mano: `tar xzf dsm-final.tar.gz && cd dsm && ./lab.sh preparar` para confirmar que compila.
- [ ] Decidir cuál computadora es el **monitor** (nodo 0): ahí se corren las aplicaciones y el panel.
- [ ] Llevar un archivo grande para la demo (un video de 50–200 MB).

---

## Mañana en el laboratorio

### 1. En CADA computadora (en todas)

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

- Solo las computadoras que van a participar. Hasta 20 computadoras (0 a 19, sin saltarse números).
- Números del 0 en adelante, sin saltarse ninguno.

Copiar **ese mismo** `lab.conf` a la carpeta `dsm` de las demás (USB). No editarlo a mano en cada una.

### 3. Preparar cada computadora

```
./lab.sh preparar
```

Revisar que diga `NODO 0: el MONITOR` o `NODO n: nodo de MEMORIA`, y que la **huella de lab.conf** sea la misma en
todas (si una difiere, copiar de nuevo el archivo).

### 4. Encender los nodos de memoria (todas menos la 0)

```
./lab.sh memoria
```

Queda encendido (cada 5 s muestra nodos en línea, memoria usada y páginas servidas). No se vuelve a tocar.

### 5. En el monitor (nodo 0)

Terminal 1, panel en vivo con toda la información de los nodos:

```
./lab.sh panel
```

En `lab.conf` los nodos 0 y 1 llevan la IP del monitor (`app_nodes = 2`) y los de memoria van del 2 en adelante.
Terminales 2 y 3, las aplicaciones (corren solo aquí, con hilos, hasta dos a la vez; sus datos viven en los nodos de memoria):

```
./lab.sh mm                       # matrices 1024x1024, 4 hilos
./lab.sh sort                     # 20 millones de enteros, 4 hilos   (./lab.sh sort 50000000 4)
./lab.sh datos && ./lab.sh sort numeros.txt   # datos reales: tamaños de los archivos del disco -> ordenado.txt
./lab.sh guardar video.mp4        # archivo grande a la memoria de los nodos (bloques de 16 MiB)
./lab.sh leer video.mp4 copia.mp4 # lo trae por la red, verifica CRC32
./lab.sh borrar video.mp4         # libera la memoria
```

### 6. Consultas

```
./lab.sh nodos                 # estado de los nodos visto por cada uno
./lab.sh ctl stats             # estadísticas de cada nodo
./lab.sh ctl pages             # tabla de páginas de cada nodo
./lab.sh ctl allocs            # qué proceso tiene qué memoria
./lab.sh web                   # páginas HTML de cada nodo (abrir en el navegador del monitor; /global = todo)
```

Demo de caída: Ctrl+C a la app del monitor a mitad de un `sort`: los nodos de memoria lo detectan, liberan lo de ese
proceso y la siguiente app funciona normal. Ctrl+C a un nodo de memoria: el panel lo marca y la siguiente app sigue
con los demás (aviso "el nodo N no está en línea").

---

## Si algo falla

| Síntoma | Causa probable | Qué hacer |
|---|---|---|
| `no está en [nodes]` | la IP de esa computadora no está en `lab.conf` | revisar `hostname -I`; o forzar: `NODO=3 ./lab.sh memoria` |
| `las aplicaciones se corren solo en el MONITOR` | esa computadora no es el nodo 0 | ahí va `./lab.sh memoria` |
| `ningún nodo de memoria en línea` | no se corrió `./lab.sh memoria` o no se ven en la red | encenderlos; `ping <ip>`; revisar firewall |
| en el panel un nodo `no responde` o CONEX incompleto | firewall o IP equivocada | `sudo ufw allow 28200:28299/tcp`; probar `ping <ip>` |
| `se rechaza al nodo N ... crc` | `lab.conf` distinto en esa computadora | copiar de nuevo el mismo archivo (comparar huella) |
| `no se puede escuchar ... Address already in use` | quedó un programa viejo corriendo | `pkill -f apps/` y volver a intentar |
| `DSM: acceso a memoria compartida fallido` | un nodo de memoria se cayó a media ejecución | volver a correr la app en el monitor |
| `falta gcc/make` y no hay sudo | la máquina no tiene compilador | compilar en otra Linux igual y copiar la carpeta `dsm` |

---

## Detalles útiles

- Puertos usados: TCP 28200–28299 (rango asignado: 28200–28299).
- `make test` corre todas las pruebas automáticas en una sola máquina (~5 min).
- Programa propio con la API: `gcc -O2 -Iinclude mi_programa.c libdsm.a -lpthread -o mi_programa`.
- Más detalle: `README.md` y `docs/informe_final.pdf`.
