# Informe — Servidor Proxy SOCKSv5

**TPE - Protocolos de Comunicación 2026/2 - Grupo 14**

---

## 1. Índice

1. Índice
2. Descripción de los protocolos y aplicaciones desarrolladas
3. Problemas encontrados durante el diseño y la implementación
4. Limitaciones de la aplicación
5. Posibles extensiones
6. Conclusiones
7. Ejemplos de prueba
8. Guía de instalación detallada
9. Instrucciones para la configuración
10. Ejemplos de configuración y monitoreo
11. Documento de diseño del proyecto

---

## 2. Descripción de los protocolos y aplicaciones desarrolladas

### 2.1 Arquitectura general

El servidor corre todo sobre un solo hilo que atiende todas
las conexiones mediante el uso `pselect`. No se utilizan fork ni threads para 
eliminar el overhead de crear procesos/hilos para cada cliente, que es muy costoso
en recursos. 

El ciclo de vida del servidor es el:

```
parse_args → setup sockets pasivos (SOCKS + management, IPv4 e IPv6, O_NONBLOCK)
           → select_init / select_new(1024)
           → register(pasivos, OP_READ)
           → loop select_select() hasta SIGINT/SIGTERM
           → cleanup
```

### 2.2 Código base de la cátedra

Se utilizó como base para la implementación del proyecto el código provisto
por la cátedra en el Campus.

Todo el código de la cátedra se atribuye en el header de cada archivo con:
```c
/* Basado en código de Juan F. Codagnone — Protocolos de Comunicación, ITBA */
```

### 2.3 Protocolo SOCKSv5 (RFC 1928)

Solo se implementa el comando `CONNECT` (no `BIND` ni `UDP ASSOCIATE`). Cualquier cliente
que pida otro comando recibirá el código de respuesta `REP 0x07` (command not supported) 
y cerrará la conexión.

Como método de autenticación se acepta únicamente el método `0x02`
(USERNAME/PASSWORD, RFC 1929). Si el cliente no ofrece `0x02`, se responde `0xFF`
(no hay métodos aceptables) y se cierra la conexión, como indica el RFC.

**Destinos soportados:**

| Address Type `ATYP` | Implementación |
|---|---|
| IPv4 (`0x01`) | `connecting_start` con `AI_NUMERICHOST` |
| IPv6 (`0x04`) | ídem a IPv4 |
| FQDN (`0x03`) | `resolv_init` → thread `getaddrinfo` → `connecting_try_next` |

Como la resolución de nombres es un proceso intrínsecamente bloquenate, su ejecución
se hace en un thread aparte, para mantener al servidor no bloqueante. Cuando termina,
despierta al select usando `SIGALARM` y el proceso principal lo trata como un write
cualquiera. De esta manera, la creación del thread paralelo ocurre de manera 
transparente para el proceso principal.

**Robustez en los intentos de conexión con múltiples IPs:** Como un FQDN puede resolver 
a múltiples direcciones IP se ` itera sobre la lista `addrinfo` hasta lograr conectar con 
una o agotar todas (`connecting.c:63-100`).

**Mapeo de `errno` → `REP`:**

Para utilizar toda la potencia del protocolo para reportar fallos al cliente, se utiliza
el siguiente mapeo:

| Situación | REP |
|---|---|
| `ENETUNREACH` | `0x03` |
| `EHOSTUNREACH` | `0x04` |
| `ECONNREFUSED` | `0x05` |
| `ETIMEDOUT` | `0x06` |
| `CMD` ≠ `CONNECT` | `0x07` |
| `ATYP` no soportado | `0x08` |
| Otros / internos | `0x01` |

### 2.4 Autenticación (RFC 1929)

Tras la negociación de métodos de autentiación, el servidor verifica las credenciales  contra la tabla de usuarios con `users_check` y responde `0x01 0x00` (OK) o `0x01 0x01` (fallo) y cierra la conexión en caso de fallo.

La tabla de usuarios soporta hasta 10 entradas (definición en `args.h`), cargadas al inicio con `-u nombre:clave`. La gestión se realiza con el protocolo de management (ver §2.5).

### 2.5 Protocolo de monitoreo

**Decisión de diseño:** protocolo de texto plano, una línea por mensaje (LF como
terminador, sin CR+LF), sobre TCP. 
Se eligió texto sobre binario para simplificar el debuggeo. De esta manera 
un administrador podría conectarse con una herramienta como `netcat`.
Además, el cliente `mgmt-client` provee un CLI con sus propios comandos.

El protocolo está documentado en detalle en `rfc-monitoreo.txt`.

### 2.6 Estado COPY y half-close

Una vez establecida la conexión con el origen, el proxy entra en estado `COPY`. Es decir, está 
listo para hacer el intercambio de información entre cliente y origen.
Se mantienen la conexión como dos mitades de dúplex independientes:

- `cliente -> origen`: buffer `read_buffer`, fds cliente_fd (OP_READ) + origin_fd (OP_WRITE).
- `cliente <- origen`: buffer `write_buffer`, fds origin_fd (OP_READ) + client_fd (OP_WRITE).

Cada mitad tiene su propia máscara de intereses. Los intereses de cada fd se calculan 
según el espacio libre en el buffer receptor y los datos pendientes en el buffer emisor.

Cuando uno de los extremos envía EOF, la mitad correspondiente
desactiva `OP_READ` y, si el buffer del otro lado ya está vacío, se cierra el fd contrario 
(half-close). El `close()` definitivo se hace al desregistrar el 
fd del select.

---

## 3. Problemas encontrados durante el diseño y la implementación

### 3.1 Bug TCP pipelining (hello + auth en un solo write)

Si el cliente mandaba el mensaje de hello y el de auth en un solo
`write()` TCP, el servidor procesaba el hello y luego se quedaba esperando
que llegue el auth que ya tenía en el buffer.

Cuando el servidor termina `HELLO_READ` y pasa a `HELLO_WRITE`, el interés
del fd cambia a `OP_WRITE`. Los bytes del auth ya estaban en el **buffer de la aplicación**, leído 
con el hello con el `recv()`. Al cambiar el interés a `OP_WRITE`,
el select no vuelve a llamar al handler de lectura, así que los bytes del auth
quedaban en el buffer hasta el próximo ciclo. Si un cliente se quedaba esperando
la respuesta de auth antes de seguir, ambos lados quedan bloqueados esperándose
entre sí.

Para corregirlo, al entrar a `auth_read_init`, si el buffer de
lectura ya contiene datos (bytes del auth que vinieron con el hello) se procesan
en el mismo momento.

### 3.2 Límite de FD_SETSIZE

`select()` tiene un límite fijo de `FD_SETSIZE` (1024 en Linux). Con 500
conexiones SOCKS simultáneas se usan aproximadamente 1000 fds (una para el
cliente y otra para el origen), más stdout/stderr (stdin se cierra al arrancar)
y los sockets pasivos de SOCKS (IPv4 e IPv6) y management. Se cumple con el requerimiento
de mínimo 500 conexiones, pero con poco margen.

Por facilidad de implementación, y por familiaridad con la API de select(), además de que 
igual nos permitía cumpli con la consigna, decidimos utilizar el select() a pesar de esta limitación.

### 3.3 Access log con timestamps fijos de tiempo de compilación

El logger de la cátedra (`logger.h`) usa las macros `__DATE__`/`__TIME__` para
generar el timestamp, que se fija en el momento de compilación. 

Se corrigió `logger.h`  para tomar la hora real con `time(NULL)` + `strftime` en
cada invocación de `LOG(...)`, en vez de las macros de compilación. El formato del
access log (`accesslog_write`) incluye el destino de la conexión (`dest_ip`).

### 3.4 Crecimiento indefinido del pool_size

El código provisto por la cátedra no decrementaba `pool_size` al sacar una entrada del
pool, lo que hacía que el contador creciera indefinidamente. Se corrigió
añadiendo `pool_size--` en `socks5_new()` al eliminar una entrada del pool
(`socks5nio.c`).

### 3.5 Mezcla de contadores de métricas entre conexiones

El módulo de management (`mgmt.c`) llevaba sus propios contadores en una variable global 
en paralelo a los de `metrics.c`. 
Luego, el comando METRICS devolvía ese propio contador, distinto al estado real. 
Se eliminó la variable global y se hizo que mgmt consutle directamente metrics_get(&m), 
teniendo una única fuente de verdad para las métricas del servidor.

---

## 4. Limitaciones de la aplicación

| Limitación | Detalle |
|---|---|
| FD_SETSIZE = 1024 | Se usa `select()` como selector. El límite real medido es **508 conexiones simultáneas**. El default `max_connections=500` mantiene 8 FDs de margen. |

---

## 5. Posibles extensiones

1. **Reemplazar `select()` por `poll()`/`epoll()`**: cambio interno en
   `src/lib/select.c` sin modificar la API pública. Permitiría escalar a miles de conexiones simultáneas.

2. **Cifrado del canal de management**: Las credenciales del
   administrador hoy viajan en texto plano sin cifrar; aceptable solo en loopback.

3. **Rate limiting en management**: limitar intentos de autenticación fallidos para
   prevenir ataques de fuerza bruta.

---

## 6. Conclusiones

Como conclusión, el concepto general que nos llevamos de este TP, y de todos los TPs que hicimos a lo largo de este año, es el de "responsabilidad de código". 

Como futuros ingenieros informáticos, creemos que la IA y los agentes van a ser herramientas que nos acompañarán
a lo largo de toda nuestra trayectoria profesional. Poder usarlos para hacer nuestras tareas a mayor velocidad
va a ser un requisito indispensable para nosotros. Este año, el uso intensivo de IA irrumpió en nuestras vidas y
en la realización de nuestros TPs. Fuimos aprendiendo a usarla como herramienta, y creemos que la transición 
importante que hicimos desde marzo a hoy es comenzar a usarla para hacer mejores trabajos, y no solo para hacerlos más rápido 
y con menor esfuerzo.

Acá es donde aparece el concepto de "responsabilidad de código" y el nuevo desafío que se nos presenta
como ingenieros y como dueños del código que producimos. Creemos que debemos usar IA para hacer nuestros trabajos, pero no solo usarla mucho, sino que también hacerlo de manera correcta. No porque sea más simple de esta manera, si no que también porque es lo que hoy se usa en la industria y lo que deberemos usar (y ya estamos usando) en nuestros primeros trabajos. Con esto nos referimos a que no queremos negarnos a la realidad de hoy en dia, sino aprovecharla e intentar destacar frente al uso de la misma.

El desafío entonces está en poder usar todas las herramientas que tenemos a disposición, pero sin perder el contacto con el código que estamos creando a nuestro nombre y cuyas consecuencias deberemos asumir personalmente. 

Creemos que es de crucial importancia poder entender como funcionan los sistemas que diseñamos, poder iterar sobre 
ellos y poder arreglarlo ante errores y fallos. No solo esto, si no que también poder presentar el proyecto a otros e incluso venderlo. Al final del día, la IA debe seguir siendo una herramienta, nunca una necesidad.

Dicho esto, y cometiendo la falta que comete quien señala una falencia sin aportar una solución, también querríamos agregar que los TPs, como los tratamos tradicionalmente, hoy en día no nos parece la mejor alternativa de aprendizaje académico. Sentarnos a hacer las cosas por nuestra cuenta resultaba ser una gran oportunidad de aprendizaje hace uno o dos años (tal vez hasta hace 6 meses incluso) pero hoy creemos que hay mejor maneras de sacarle provecho al privilegio que tenemos de estar en una misma clase con expertos en las materias que vemos. Tal vez en vez de desarrollar proyectos grandes con IA en nuestras casas y esperar una devolución escrita dos semanas después, podríamos implementar pequeñas soluciones en los talleres con los docentes, pensando y viendo los conceptos de las materias puestos en práctica en la vida real, entendiendo como los analizan y trabajan los expertos.

Hoy en día, entender los conceptos fundamentales de las cosas, el Por Qué y Para Qué, nos parece mucho más importante que el Cómo, y eso es también lo que esperaríamos en nuestras materias. Tenemos la suerte de que el Cómo ya no importa tanto, y como ingenieros podemos concentrar todos nuestros recursos en armar y diseñar soluciones, sin perder tanto tiempo en la implementación. Seguramente, si no usáramos IA para hacer este trabajo aprenderíamos más, nos toparíamos con problemas que solo podríamos resolver buscando documentación, leyendo RFCs, tocando código. Las preguntas que nos hacemos simplemente es: ¿Sigue siendo esta la mejor manera de aprender hoy en día? ¿Va a ser esta la manera en la que trabajemos en nuestra vida profesional? La IA no debe ser enemiga del aprendizaje, al contrario, creemos que puede ser una herramienta para potenciar nuestro aprendizaje y nuestras capacidades. Solo hay que trabajar en como lograr eso. 

Pudimos aprovechar este TPE como una instancia de aprendizaje, para ver aplicaciones reales de los conceptos vistos en clase y aprender a usar de manera eficiente las herramientas de las que disponemos para hacerlo mientras aprendemos. Nos gustó poder entender como funciona un servidor, entidad que hasta antes de cursar la materia nos resultaba un objeto abstracto ubicado en algún lugar remoto. 
---

## 7. Ejemplos de prueba

### Caso 1 — Conexión básica (IPv4 y FQDN)

```bash
# Iniciar el servidor con un usuario
./socks5d -u hola:123

# Conexión IPv4 directa
curl -x socks5://hola:123@127.0.0.1:1080 http://example.com/
# Resultado esperado: HTML de example.com

# Conexión via FQDN (resuelve en thread aparte)
curl --socks5-hostname hola:123@127.0.0.1:1080 http://example.com/
# Resultado esperado: HTML de example.com
```

**Resultado observado:** ambos comandos retornan HTML con status 200.

---

### Caso 2 — Connection refused

```bash
# Puerto 9 no tiene servicio
curl -x socks5://hola:123@127.0.0.1:1080 http://127.0.0.1:9/
```

**Resultado observado:**
```
curl: (97) Can't complete SOCKS5 connection to 127.0.0.1. (5)
```

El `(5)` indica que curl recibió `REP 0x05` (connection refused), que es el código correcto para `ECONNREFUSED`. El `97` es el código de error de curl para fallo en proxy SOCKS5.


---

### Caso 3 — Pipelining TCP

```python
import socket, time

s = socket.socket()
s.connect(('127.0.0.1', 1080))

# Hello + auth en un solo sendall (pipelining)
s.sendall(b'\x05\x01\x02'          # hello: VER=5, NMETHODS=1, METHOD=0x02
          b'\x01\x04hola\x03123')  # auth: VER=1, ULEN=4, "hola", PLEN=3, "123"

time.sleep(2)
s.settimeout(0.5)
data = b''
try:
    while True:
        d = s.recv(100)
        data += d if d else b''
except:
    pass

print(data.hex())   # Imprime "05020100": respuesta al hello (0502) + respuesta auth OK (0100)
s.close()
```

**Resultado observado:** `05020100` (respuesta al hello seguida de respuesta auth OK).
Ambos mensajes se procesan en el mismo ciclo del select.


---

### Caso 4 — Management

```bash
# Las credenciales por defecto (admin:admin) se activan cuando management
# escucha en loopback (-L 127.0.0.1 ).
# Con -L en otra dirección el servidor exige -a <admin>:<pass>.
./mgmt-client -u admin -p admin metrics
```

**Resultado observado:**
```
conexiones_historicas=2
conexiones_concurrentes=0
conexiones_pico=1
bytes_cliente_a_origen=0
bytes_origen_a_cliente=0
bytes_totales=0
auth_ok=2
fallos_auth=0
rep_0x00=0
rep_0x01=0
rep_0x02=0
rep_0x03=0
rep_0x04=0
rep_0x05=1
rep_0x06=0
rep_0x07=0
rep_0x08=0
```

El servidor envía el banner `MGMT 1.0`, autentica con `AUTH <user> <pass>` y responde
el comando `METRICS` con una línea `clave=valor` por métrica.

---

### Caso 5 — Access log

```bash
python3 -m http.server 8888 &>/dev/null &
./socks5d -u hola:123 &
sleep 1
curl -x socks5://hola:123@127.0.0.1:1080 http://127.0.0.1:8888/ -s -o /dev/null
cat access.log
```

**Resultado observado en `access.log`:**
```
2026-12-08T03:00:58Z event=request user=hola client=127.0.0.1:60850 atyp=ipv4 dest=127.0.0.1:8888 ip=127.0.0.1 rep=0x00
```

Timestamp ISO-8601 en UTC con la hora real del evento. Los campos son: usuario
autenticado, IP:puerto del cliente, tipo de dirección, destino solicitado, IP resuelta
y código de respuesta SOCKS5.


---

### Caso 6 — Compilación

```bash
make        # gcc: 0 warnings, 0 errors
make test   # todos los tests pasan
```

`make` compila con 0 warnings y 0 errores tanto con gcc como con clang, y genera
`socks5d` y `mgmt-client`. Se recomienda correr `make test` antes de la entrega.

---

### Pruebas de stress
 
**Entorno de prueba:**
- Sistema: WSL2 Ubuntu, misma máquina (loopback), `socks5d` compilado con `-O2`
- Cliente: script Python 3.12 asyncio con handshake SOCKS5 manual (`stress/stress_test.py`)
- Target del proxy: servidor TCP de echo local (`stress/echo_server.py`) en puerto 9000
- 3 runs independientes; los resultados mostrados son el promedio de los 3 runs
- Límite de FDs del cliente ampliado con `ulimit -n 4096` antes de cada run
 
---
 
#### S1 — Máxima cantidad de conexiones simultáneas
 
Se abren N conexiones que completan el handshake SOCKS5, aumentando N hasta observar rechazos para
encontrar el máximo de conexiones simultáneas.
 
| N intentado | Conexiones aceptadas | Rechazadas | Handshake avg |
|---:|---:|---:|---:|
| 100 | 100 | 0 | 15.7 ms |
| 200 | 200 | 0 | 25.3 ms |
| 300 | 300 | 0 | 44.9 ms |
| 400 | 400 | 0 | 75.6 ms |
| 500 | 500 | 0 | 167.5 ms |
| **510** | **500** | **10** | 160.4 ms |
| 550 | 500 | 50 | 110.8 ms |
| 600 | 500 | 100 | 291.3 ms |
 
Con el default `max_connections=500` se aceptan exactamente 500 conexiones; las
excedentes se cierran durante el handshake SOCKS5 (sin TCP RST).
 
Para hallar el techo real se repitió la prueba con `max_connections=0` (sin límite),
en pasos de 1 conexión al llegar a 500:
 
| N intentado | Aceptadas | Fallidas |
|---:|---:|---:|
| 507 | 507 | 0 |
| 508 | 508 | 0 |
| **509** | **508** | **1** ← primer fallo |
| 510 | 507 | 3 |
| 515 | 502 | 13 |
| 520 | 497 | 23 |
 
El límite real es **508 conexiones**, como se esperaba por el valor de `FD_SETSIZE = 1024`.
Cada conexión usa 2 FDs (cliente y origen), más los FDs de overhead del servidor. El default de 500
deja margen; superar 508 requeriría reemplazar `select()` por `epoll` (ver §5).
 
---
 
#### S2 — Degradación del throughput
 
N conexiones transfieren datos en loop durante 10 segundos contra el echo server,
para medir cómo escala el throughput con la carga.
 
| N conexiones | Throughput total | Por conexión |
|---:|---:|---:|
| 1 | 16.8 MB/s | 16,799 KB/s |
| 5 | 51.5 MB/s | 10,294 KB/s |
| 10 | 57.4 MB/s | 5,742 KB/s |
| 25 | 62.8 MB/s | 2,511 KB/s |
| 50 | 62.1 MB/s | 1,242 KB/s |
| 100 | 66.8 MB/s | 668 KB/s |
| 200 | 72.2 MB/s | 361 KB/s |
| 300 | 65.6 MB/s | 219 KB/s |
| 400 | 68.8 MB/s | 172 KB/s |
| 500 | 71.2 MB/s | 142 KB/s |
 
A partir de N=25 el total se satura en alrededor de **~65–72 MB/s**,
comportamiento consistente con el `select()` monohilo repartiendo tiempo entre
conexiones (throughput por conexión cae ~118× entre N=1 y N=500).
 
---
 
#### S3 — Latencia (P50 / P90 / P99)
 
N prcocesos ejecutan 100 ciclos completos cada uno (conexión, handshake SOCKS5, envío
de 64 bytes, recepción del eco y cierre), para medir la latencia del servidor bajo 
distintos niveles de carga.
 
| N workers | P50 | P90 | P99 | Mediciones |
|---:|---:|---:|---:|---:|
| 1 | 1.84 ms | 3.17 ms | 14.75 ms | 100 |
| 10 | 7.32 ms | 10.08 ms | 12.91 ms | 1,000 |
| 50 | 27.74 ms | 39.73 ms | 88.05 ms | 5,000 |
| 100 | 45.89 ms | 58.43 ms | 99.09 ms | 10,000 |
| 200 | 83.61 ms | 102.90 ms | 179.28 ms | 20,000 |
| 400 | 155.96 ms | 205.66 ms | 294.27 ms | 40,000 |
 
El percentil 50 crece casi linealmente con N (×85 entre N=1 y N=400). 
El percentil 99 crece más rápido: con muchos FDs activos, algunas conexiones
pueden llegar a esperar varios ciclos del select antes de ser atendidas.
 
---
 
#### S4 — Tasa de error al superar `max_connections`
 
Se superan los límites `max_connections=50` y `max_connections=500` (default) para
verificar que el servidor acepte exactamente hasta la cantidad máxima y rechace al resto.
 
**Con `max_connections=50`:**
 
| N intentado | Aceptadas | Error % |
|---:|---:|---:|
| 40 | 40 | 0% |
| 50 | 50 | 0% |
| 55 | 50 | 9.1% |
| 60 | 50 | 16.7% |
| 100 | 50 | 50.0% |
 
**Con `max_connections=500`:**
 
| N intentado | Aceptadas | Error % |
|---:|---:|---:|
| 480 | 480 | 0% |
| 500 | 500 | 0% |
| 510 | 500 | 2.0% |
| 600 | 500 | 16.7% |
| 800 | 500 | 37.5% |
 
En los 3 runs se aceptan **exactamente `max_connections`** conexiones. El rechazo es
siempre un cierre durante el handshake SOCKS5: el cliente recibe EOF, sin TCP RST
ni timeout.
 
---
 
#### S5 — Efecto de `idle_timeout` en la recuperación de recursos
 
Se abren 50 conexiones que completan el handshake SOCKS5 y no envían datos, para
medir si el servidor las cierra según `idle_timeout`, y cuándo.
 
| `idle_timeout` | Cerradas por servidor | Tiempo promedio |
|---:|---:|---:|
| 0 (deshabilitado) | 0 / 50 | — |
| 10 s | 50 / 50 | 10.03 s |
| 30 s | 50 / 50 | 29.74 s |
 
Con timeout habilitado se cierra el **100% de las conexiones inactivas** con una
precisión de ±0.3 s. Protege contra slow clients o ataques de DOS (Denial Of Service).
 
---

## 8. Guía de instalación detallada

### Dependencias

**Linux (Debian/Ubuntu):**
```bash
sudo apt install build-essential check pkg-config
```

**macOS (Homebrew):**
```bash
brew install check pkg-config
```

Requisitos mínimos: `gcc` o `clang` con soporte C11, `make`, `pthread`.
La librería `check` y `pkg-config` son necesarias solo para `make test`.

### Compilación

```bash
# Clonar el repositorio
git clone https://github.com/svillanueva22/tpe_protos
cd tpe_protos

# Build de producción (socks5d y mgmt-client en la raíz)
make

# Tests unitarios (requiere check)
make test

# Build con AddressSanitizer y UBSan (para desarrollo)
make debug

# Limpiar
make clean
```

Los objetos intermedios se depositan en `build/` (o `build/debug/` con
`make debug`). Los binarios `socks5d-debug` y `mgmt-client-debug` tienen nombre
diferente a propósito: **las pruebas de stress siempre se hacen con `./socks5d`**
(sin sanitizers).

Flags de compilación:
```
-std=c11 -Wall -Wextra -pedantic -g -D_POSIX_C_SOURCE=200112L -pthread
```

`_POSIX_C_SOURCE=200112L` es necesario porque `-std=c11` oculta `getaddrinfo`,
`sigaction` y `strdup`.

### Binarios generados

| Binario | Target | Descripción |
|---|---|---|
| `./socks5d` | `make` | Servidor SOCKSv5 + servidor de management |
| `./mgmt-client` | `make` | Cliente CLI del protocolo de management |
| `./socks5d-debug` | `make debug` | Servidor con ASan/UBSan |
| `./mgmt-client-debug` | `make debug` | Cliente con ASan/UBSan |

---

## 9. Instrucciones para la configuración

### Opciones de `socks5d`

| Opción | Significado | Default |
|---|---|---|
| `-h` | Imprime la ayuda y termina | |
| `-v` | Imprime la versión y termina | |
| `-l <addr>` | Dirección donde escucha SOCKS | `0.0.0.0` y `::` |
| `-p <port>` | Puerto SOCKS | `1080` |
| `-L <addr>` | Dirección donde escucha management | `127.0.0.1` |
| `-P <port>` | Puerto de management | `8080` |
| `-u <user>:<pass>` | Usuario del proxy (repetible, hasta 10) | |
| `-a <admin>:<pass>` | Credenciales del administrador de management | `admin:admin` (solo si `-L` es loopback) |

Si no se especifica `-l`, el servidor escucha en `0.0.0.0:1080` (IPv4) y `:::1080`
(IPv6) simultáneamente. `IPV6_V6ONLY` está activado para que `::` no capture
también el tráfico IPv4, permitiendo bindear ambas familias al mismo puerto.

**Configuración en runtime:** Los parámetros `max_connections`, `idle_timeout`,
`connect_timeout` y `log_level` se pueden leer y modificar en runtime
usando `CONFIG GET` / `CONFIG SET` del protocolo de management
(ver `rfc-monitoreo.txt` §6).

### Opciones de `mgmt-client`

| Opción | Significado | Default |
|---|---|---|
| `-h` | Imprime la ayuda y termina | |
| `-v` | Imprime la versión y termina | |
| `-L <addr>` | Dirección del servidor de management | `127.0.0.1` |
| `-P <port>` | Puerto del servidor de management | `8080` |
| `-u <usuario>` | Usuario administrador (requerido) | |
| `-p <password>` | Contraseña del administrador (requerido) | |

### Inicio básico

```bash
# Un usuario de proxy, opciones por defecto
./socks5d -u user1:clave1

# Escuchar en interfaz específica, management en puerto no-default
./socks5d -l 192.168.1.10 -p 1080 -L 127.0.0.1 -P 9090 -u user1:clave1

# Múltiples usuarios
./socks5d -u user1:clave1 -u user2:clave2 -u user3:clave3
```

---

## 10. Ejemplos de configuración y monitoreo

### Uso del cliente `mgmt-client`

```bash
# Consultar métricas
./mgmt-client -u admin -p admin metrics

# Listar usuarios del proxy
./mgmt-client -u admin -p admin users list

# Agregar un usuario
./mgmt-client -u admin -p admin users add nuevouser nuevapass

# Eliminar un usuario
./mgmt-client -u admin -p admin users del nuevouser

# Cambiar la contraseña de un usuario
./mgmt-client -u admin -p admin users passwd nuevouser otraclave

# Leer una clave de configuración
./mgmt-client -u admin -p admin config get log_level

# Cambiar nivel de log en runtime (sin reiniciar)
./mgmt-client -u admin -p admin config set log_level DEBUG

# Cerrar la sesión de management
./mgmt-client -u admin -p admin quit
```

El protocolo completo (formato de mensajes, códigos de error, estados de sesión,
consideraciones de seguridad, claves de configuración) está documentado en `docs/rfc-monitoreo.txt`.

---

## 11. Documento de diseño del proyecto

### 11.1 Diagrama de módulos

```
┌─────────────────────────────────────────────────────────────────┐
│                         socks5d                                 │
│                                                                 │
│  ┌────────────┐   ┌──────────────┐   ┌─────────────────────┐    │
│  │ src/server │   │  src/socks5  │   │     src/mgmt        │    │
│  │  main.c    │   │  socks5nio.c │   │  mgmt.c             │    │
│  │  args.c    │   │  hello.c     │   └─────────────────────┘    │
│  │  users.c   │   │  auth.c      │                              │
│  │  metrics.c │   │  request.c   │   ┌─────────────────────┐    │
│  │  accesslog │   │  resolv.c    │   │     src/utils       │    │
│  └────────────┘   │  connecting.c│   │  logger.c           │    │
│                   │  copy.c      │   │  util.c             │    │
│                   └──────────────┘   └─────────────────────┘    │
│                                                                 │
│  ┌────────────────────────────────────────────────────────────┐ │
│  │                       src/lib  (cátedra)                   │ │
│  │  select.c   buffer.c   stm.c   parser.c   netutils.c       │ │
│  └────────────────────────────────────────────────────────────┘ │
└─────────────────────────────────────────────────────────────────┘

┌─────────────────────────────────────────────────────────────────┐
│                       mgmt-client                               │
│  src-client/main.c   src-client/args.c   src/utils/tcpClientUtil│
└─────────────────────────────────────────────────────────────────┘
```

### 11.2 Máquina de estados de las conexiones

```
HELLO_READ ──► HELLO_WRITE
                   │
                   ▼
              AUTH_READ ──► AUTH_WRITE
                                │
                                ▼
                          REQUEST_READ
                               │
               ┌───────────────┴───────────────┐
           FQDN│                               │IP/IPv6
               ▼                               ▼
       REQUEST_RESOLV                    connecting_start()
       (thread getaddrinfo)                    │
               │                               │
               └───────────────┬───────────────┘
                               ▼
                      REQUEST_CONNECTING
                      (suscripto OP_WRITE)
                               │
                               ▼
                         REQUEST_WRITE
                               │
                               ▼
                              COPY
                               │
                     ┌─────────┴──────────┐
                     ▼                    ▼
                SOCKS_DONE           SOCKS_ERROR
```
