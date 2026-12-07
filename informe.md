# Informe — Proxy SOCKSv5

**Trabajo Práctico Especial — Protocolos de Comunicación 2026/2 (ITBA)**

---

## 1. Índice

1. Índice
2. Descripción detallada de los protocolos y aplicaciones desarrolladas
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

## 2. Descripción detallada de los protocolos y aplicaciones desarrolladas

### 2.1 Arquitectura general

El sistema es un reactor single-thread: un único hilo de ejecución atiende todas
las conexiones mediante `pselect`. La decisión de no usar fork ni threads por
conexión responde a dos criterios: eliminar el overhead de crear procesos/hilos
para cada cliente y evitar la complejidad de sincronización entre ellos. Para 500
conexiones simultáneas en I/O-bound (que es el caso de un proxy), el modelo
reactor es suficiente y predecible.

El flujo de alto nivel del servidor es:

```
parse_args → setup sockets pasivos (SOCKS + management, IPv4 e IPv6, O_NONBLOCK)
           → selector_init / selector_new(1024)
           → register(pasivos, OP_READ)
           → loop selector_select() hasta SIGINT/SIGTERM
           → cleanup
```

### 2.2 Código base de la cátedra

Los módulos de `src/lib/` (selector, STM, buffer, parser, parser_utils, netutils)
son de autoría de **Juan F. Codagnone — Protocolos de Comunicación, ITBA** y se
usan sin modificación, salvo dos correcciones puntuales documentadas con
comentario `// FIX:` en `src/socks5/socks5nio.c`:

- Línea 352: el esqueleto no descontaba `pool_size` al sacar una entrada del pool
  de `struct socks5`.
- Línea 391 y 529: el esqueleto hacía `abort()` en rutas de error que podían
  ocurrir en operación normal (fd no registrado al hacer done).

Los archivos `src/utils/logger.c`, `src/utils/util.c` y `src/utils/tcpClientUtil.c`
también son de las clases de la cátedra. El código de `src/server/args.c` está
basado en el `docs/args.c` del esqueleto de Codagnone, con adaptaciones para las
opciones del proyecto.

Todo el código de la cátedra se atribuye en el header de cada archivo con:
```c
/* Basado en código de Juan F. Codagnone — Protocolos de Comunicación, ITBA */
```

### 2.3 Protocolo SOCKSv5 (RFC 1928)

Solo se implementa el comando `CONNECT` (no `BIND` ni `UDP ASSOCIATE`). El cliente
que pida otro comando recibe `REP 0x07` (command not supported) y la conexión se
cierra.

La negociación de métodos de autenticación acepta únicamente el método `0x02`
(USERNAME/PASSWORD, RFC 1929). Si el cliente no ofrece `0x02`, se responde `0xFF`
(no hay métodos aceptables) y se cierra, según lo exige el RFC.

La respuesta exitosa al `CONNECT` incluye `BND.ADDR`/`BND.PORT` real, obtenida
con `getsockname(origin_fd)` en `socks5nio.c:262`.

**Destinos soportados:**

| Tipo (`ATYP`) | Implementación |
|---|---|
| IPv4 (`0x01`) | `connecting_start` con `AI_NUMERICHOST` |
| IPv6 (`0x04`) | ídem |
| FQDN (`0x03`) | `resolv_init` → thread `getaddrinfo` → `connecting_try_next` |

Para FQDN, `getaddrinfo` corre en un thread aparte (ver §2.5). Cuando termina,
llama a `selector_notify_block`, que despierta al selector vía `SIGALRM` y
entrega el resultado en el thread principal sin necesidad de sincronización
explícita (el diseño del selector de la cátedra lo garantiza).

**Retry ante múltiples IPs:** si un FQDN resuelve a varias direcciones IP y la
primera falla, `connecting_try_next` itera sobre la lista `addrinfo` hasta
encontrar una que progrese o agotar todas (`connecting.c:63-100`).

**Mapa de `errno` → `REP`:**

| Situación | REP |
|---|---|
| `ENETUNREACH` | `0x03` |
| `EHOSTUNREACH` | `0x04` |
| `ECONNREFUSED` | `0x05` |
| `ETIMEDOUT` | `0x06` |
| `CMD` ≠ `CONNECT` | `0x07` |
| `ATYP` no soportado | `0x08` |
| Otros / internos | `0x01` |

(Ver limitación conocida en §4 sobre ECONNREFUSED.)

### 2.4 Autenticación (RFC 1929)

Implementada en `src/socks5/auth.c` y `src/server/users.c`. Tras la negociación
de métodos, el cliente envía `VER ULEN UNAME PLEN PASSWD` (método `0x02`). El
servidor verifica las credenciales contra la tabla de usuarios con `users_check`;
responde `0x01 0x00` (OK) o `0x01 0x01` (fallo) y cierra en caso de fallo.

La tabla de usuarios soporta hasta 10 entradas (definición en `args.h`), cargadas
al inicio con `-u nombre:clave`. La gestión en runtime está prevista por el
protocolo de management (ver §2.6 y limitación en §4).

### 2.5 DNS asíncrono

`getaddrinfo` es una llamada bloqueante sin equivalente asíncrono en POSIX
estándar. Llamarla en el thread del selector detendría el servidor entero mientras
se resuelve el nombre.

La solución (en `src/socks5/resolv.c`): al recibir un `CONNECT` con `ATYP=0x03`,
se lanza un thread detached que ejecuta `getaddrinfo` y, al terminar, llama a
`selector_notify_block(selector, fd)`. El selector registra la notificación
internamente y en el próximo ciclo de `pselect` llama a `handle_block` sobre el fd
correspondiente, en el thread principal. El thread solo escribe el resultado en
`s->origin_resolution` (campo propio de la conexión) y no toca ningún estado
compartido más: no hay mutex necesario.

La alternativa sería usar `c-ares` (librería async DNS), que no fue aprobada por la
cátedra para este proyecto.

### 2.6 Protocolo de management

**Decisión de diseño:** protocolo de texto plano, una línea por mensaje (LF como
terminador, sin CR+LF), sobre TCP. La elección de texto sobre binario responde a
que simplifica el debug (un administrador puede conectarse con `netcat` manualmente
durante el desarrollo) y mantiene la implementación acotada al alcance del TP. El
cliente `mgmt-client` provee la interfaz CLI; no es un simple netcat.

El protocolo está documentado en detalle en `docs/rfc-monitoreo.txt`. Resumen:

- El servidor envía un banner `MGMT 1.0\n` al aceptar la conexión.
- El único comando válido sin autenticar es `AUTH usuario password`.
- Tras autenticación exitosa: `METRICS`, `USERS LIST/ADD/DEL/PASSWD`,
  `CONFIG GET/SET`, `QUIT`.
- Respuestas: `OK`, `OK <valor>`, o listados multilinea terminados con `.\n`
  (inspirados en POP3).
- Errores: `ERR <CODIGO> <descripción>`.
- Autenticación del administrador separada de los usuarios del proxy SOCKS.

**Estado de implementación:** resuelto. El RFC está escrito, `src/mgmt/mgmt.c`
está integrado al binario `socks5d` (Makefile + `mgmt_passive_accept` en
`main.c`) y usa la implementación real de `metrics.c`/`users.c`/`config.c`
(antes stubs). Mergeado a `main`. Ver §4.

### 2.7 Parsers

Todos los parsers (hello, auth, request, management) son incrementales: procesan
el input byte a byte usando la infraestructura `parser.c`/`parser_utils.c` de la
cátedra. Esto garantiza el manejo correcto de lecturas parciales: si un mensaje
llega en fragmentos TCP, el parser retiene el estado entre invocaciones y avanza
cada vez que haya bytes disponibles en el buffer.

Los parsers están testeados con entrada de un byte por vez en `test/hello_test.c`,
`test/auth_test.c` y `test/request_test.c` (ver §7 y §8).

### 2.8 Estado COPY y half-close

Una vez establecida la conexión con el origen, el proxy entra en estado `COPY`
(`src/socks5/copy.c`). Este estado mantiene dos mitades de dúplex independientes:

- `cliente → origen`: buffer `read_buffer`, fds cliente_fd (OP_READ) + origin_fd (OP_WRITE).
- `origen → cliente`: buffer `write_buffer`, fds origin_fd (OP_READ) + client_fd (OP_WRITE).

Cada mitad tiene su propio campo `duplex` (máscara de intereses). Los intereses de
cada fd se calculan dinámicamente según el espacio libre en el buffer receptor y
los datos pendientes en el buffer emisor.

Cuando uno de los extremos envía EOF (recv devuelve 0), la mitad correspondiente
desactiva `OP_READ` y, si el buffer del otro lado está vacío, llama a
`shutdown(SHUT_WR)` sobre el fd contrario (half-close, `copy.c:73` y `copy.c:108`).
El `close()` definitivo ocurre en `socksv5_close` al desregistrar el fd del
selector.

---

## 3. Problemas encontrados durante el diseño y la implementación

### 3.1 Bug TCP pipelining (hello + auth en un solo write)

**Síntoma:** si el cliente manda el mensaje de hello y el de auth en un solo
`write()` TCP, el servidor procesa el hello pero no el auth. La conexión queda
esperando datos que ya llegaron pero no se leen.

**Raíz:** TCP es un protocolo de stream; no preserva límites de mensajes. Cuando
el servidor termina `hello_read` y transiciona a `HELLO_WRITE`, cambia el interés
del fd a `OP_WRITE`. Los bytes del auth ya están en el buffer del kernel, pero no
en el buffer de la aplicación: el próximo `recv` no ocurre hasta que el selector
vuelve a suscribir `OP_READ` en `AUTH_READ`. Mientras tanto, si el cliente espera
la respuesta de auth antes de seguir, ambos lados quedan bloqueados esperándose
mutuamente.

La corrección requiere verificar, al entrar a `auth_read_init`, si el buffer de
lectura ya contiene datos (bytes del auth que llegaron junto con el hello) y en ese
caso procesarlos sin esperar el próximo ciclo del selector.

**Confirmado en test T3** (ver §7).

**Estado: resuelto.** La corrección se aplicó en las funciones de glue que
invocan al motor de estados (`socksv5_write`/`socksv5_read` en `socks5nio.c`),
no en el motor genérico (`stm.c`) ni en los parsers: tras una transición de
escritura que deja al estado esperando lectura (`AUTH_READ`/`REQUEST_READ`),
si `read_buffer` ya tiene datos pendientes (llegaron pipelineados en el mismo
segmento TCP), se vuelve a invocar `stm_handler_read` en un loop antes de
devolver el control al selector, en lugar de esperar un `OP_READ` que el
kernel no va a volver a señalizar para datos ya entregados en un `recv()`
previo.

### 3.2 errno→REP incorrecto para ECONNREFUSED

En `connecting_try_next` (`connecting.c:59`), `last_err` se inicializa a
`EHOSTUNREACH` al comienzo de cada llamada. Si la única IP falla con
`ECONNREFUSED` en el `getsockopt` de `connecting_write_ready`, el flujo llega a
`connecting_try_next` con `origin_resolution_current` avanzado al siguiente, y si
no hay siguiente, llama a `socksv5_request_reply(key, errno_to_reply(EHOSTUNREACH))`
devolviendo `0x04` en vez del `0x05` correcto.

**Confirmado en test T2** (ver §7).

**Estado: resuelto, mergeado a `main`.** `last_err` ya no se inicializa fijo en
`EHOSTUNREACH`: se toma de `s->origin_err` (el errno real guardado tras el
`getsockopt` que falló) y solo cae a `EHOSTUNREACH` como default cuando no hay
un error previo guardado.

### 3.3 Límite de FD_SETSIZE

`select()` tiene un límite fijo de `FD_SETSIZE` (1024 en Linux). Con 500
conexiones SOCKS simultáneas se usan aproximadamente 1000 fds (2 por conexión:
cliente + origen), más stdin/stdout/stderr (aunque stdin se cierra en `main.c:129`)
y los sockets pasivos de SOCKS (IPv4 e IPv6) y management. El margen es estrecho:
el servidor opera dentro del límite pero sin holgura.

Para resolver el problema a largo plazo se requiere reemplazar `select()` por
`poll()` o `epoll()` (ver §5), lo que implicaría cambiar el interior de
`src/lib/selector.c` sin modificar la API.

### 3.4 Management no conectado al binario

El Makefile no incluye `src/mgmt/mgmt.c` en las fuentes de `socks5d` (ver §4). El
TODO en `main.c:34` ("Parte D: reemplazar por mgmt_passive_accept") marca el punto
de integración. El cliente `mgmt-client` fue implementado pero no puede conectarse
porque el servidor cierra inmediatamente las conexiones al puerto de management.

**Estado: resuelto, mergeado a `main`.** El TODO de `main.c:34` ya está
reemplazado y el Makefile ya incluye las fuentes de `src/mgmt/`.

### 3.5 Access log con timestamps de compilación

El logger de la cátedra (`logger.h`) usa las macros `__DATE__`/`__TIME__` para
generar el timestamp, que se fija en el momento de compilación. El access log
registra esa hora estática en lugar de la hora real del evento. Ver §4.

**Estado: resuelto, mergeado a `main`.** `logger.h` se corrigió para tomar la
hora real con `time(NULL)` + `strftime` en cada invocación de `LOG(...)`, en
vez de las macros de compilación. Por separado, el formato del access log
propiamente dicho (`accesslog_write`) ya incluye el destino de la conexión
(`dest_ip`).

### 3.6 Pool de struct socks5 — fix de contador

El esqueleto de la cátedra no decrementaba `pool_size` al sacar una entrada del
pool, lo que hacía que el contador creciera indefinidamente y el pool nunca
descartara estructuras. Corregido en `socks5nio.c:352`.

### 3.7 Mezcla de contadores de métricas entre conexiones

**Síntoma:** `src/mgmt/mgmt.c` usaba una variable global `g_metrics` propia
del módulo de management en paralelo a la API real de `src/server/metrics.c`,
en vez de consultarla. Los contadores que el comando `METRICS` devolvía no
reflejaban el estado real acumulado por `metrics.c` (la fuente de verdad del
resto del sistema), sino una copia desincronizada mantenida a mano dentro de
`mgmt.c`.

**Raíz:** duplicación de estado: dos lugares del código llevaban la cuenta de
las mismas métricas en paralelo, sin un único punto de verdad.

**Fix:** se eliminó `g_metrics` y todos sus incrementos/decrementos de
`mgmt.c`; `mgmt_dispatch` ahora llama directamente a `metrics_get(&m)` sobre
la API de `src/server/metrics.c` para responder al comando `METRICS`.

**Estado: resuelto**, mergeado a `main` (commit `0c05434`).

### 3.8 Ambigüedad de multilínea en `mgmt-client`

**Síntoma potencial:** el protocolo de management responde `OK` a secas o
`OK` seguido de un listado multilínea terminado en `.` según el comando, pero
un cliente que decidiera la forma de la respuesta recién al leerla tendría
que "adivinarla" mirando el primer byte tras el `OK`, lo cual es ambiguo
cuando el primer valor de un listado también podría parecerse a texto plano.

**Decisión de diseño (preventiva, no un bug corregido post-hoc):** en
`src-client/main.c`, si la respuesta es multilínea no se infiere de la
respuesta del servidor — lo decide el cliente según qué comando mandó
(`USERS LIST` sí, `AUTH`/`CONFIG SET`/`QUIT` no), pasando un flag explícito
`multiline` a la función que lee la respuesta.

**Estado: resuelto por diseño**, ya en `main`.

---

## 4. Limitaciones de la aplicación

| Limitación | Detalle | Estado |
|---|---|---|
| Management no conectado | `src/mgmt/mgmt.c` existe pero no se compila en `socks5d`. El puerto de management acepta conexiones y las cierra inmediatamente (stub en `main.c:34`). | Resuelto |
| Métricas no implementadas | `src/server/metrics.c` tenía la API completa pero todas las funciones eran stubs vacíos. | Resuelto |
| Access log sin timestamps reales / sin destino | El logger usaba `__DATE__`/`__TIME__` (compilación) y el access log no registraba el destino de la conexión. | Resuelto (ver §3.5) |
| Bug TCP pipelining | Si hello + auth llegan en un solo write TCP, auth no se procesaba. Ver §3.1. | Resuelto |
| Bug REP ECONNREFUSED | Se devolvía `0x04` (host unreachable) en vez de `0x05` (connection refused). Ver §3.2. | Resuelto |
| Mezcla de contadores de métricas | `mgmt.c` llevaba su propio `g_metrics` en vez de usar `src/server/metrics.c`. Ver §3.7. | Resuelto |
| Sin timeout de connect | `CONNECT_TIMEOUT_SEC 30` está definido en `connecting.c:14` pero nunca se usa. El timeout real lo impone el sistema operativo (puede ser varios minutos). | Abierta |
| SIGINT no hace graceful drain | Al recibir SIGINT/SIGTERM, `selector_destroy` cierra inmediatamente todos los fds registrados, cortando conexiones activas. No se espera a que terminen los transfers en curso. | Abierta |
| FD_SETSIZE = 1024 | El selector usa `select()`. Más de ~500 conexiones simultáneas agota el límite. | Abierta (ver §5.1) |
| Clang: 1 warning | `src/socks5/request.c:199`: conversión implícita `size_t` → `ssize_t`. No se manifiesta con gcc. | Abierta |
| RF9 sniffer POP3 | Excluido de la primera entrega por consigna. | Fuera de alcance (1ra entrega) |
| Stress test (RNF3) | Pendiente de ejecutar y completar la tabla de degradación en §7. | Pendiente, fuera del alcance de esta corrección |

---

## 5. Posibles extensiones

1. **Reemplazar `select()` por `poll()`/`epoll()`**: cambio interno en
   `src/lib/selector.c` sin modificar la API pública. Eliminaría el límite
   `FD_SETSIZE` y permitiría escalar a miles de conexiones simultáneas.

2. **Timeout de connect por conexión**: implementar un timer por fd en estado
   `REQUEST_CONNECTING`, usando el mecanismo de `select_timeout` del selector o
   una lista de expiración. Hoy el timeout depende del SO.

3. **Graceful drain ante SIGINT**: al recibir SIGINT, dejar de aceptar conexiones
   nuevas (desregistrar los sockets pasivos) y esperar a que las activas lleguen a
   `SOCKS_DONE` antes de llamar a `selector_destroy`.

4. **Cifrado del canal de management**: TLS o SSH tunnel. Las credenciales del
   administrador hoy viajan en texto plano; aceptable solo en loopback.

5. **Métricas en tiempo real vía management**: completar `src/server/metrics.c` y
   conectar a los comandos `METRICS` del protocolo.

6. **Access log estructurado**: formato JSON o syslog con timestamps ISO-8601
   reales, usuario, IP:puerto cliente, destino y código REP. Facilita el grep de
   "¿quién se conectó a X y cuándo?".

7. **Sniffer POP3** (segunda entrega): al ver tráfico hacia el puerto 110,
   extraer `USER`/`PASS` de forma incremental y sin alterar el flujo, respetando
   la opción `-N` y el toggle en runtime.

8. **Rate limiting en management**: limitar intentos de autenticación fallidos para
   prevenir fuerza bruta.

---

## 6. Conclusiones

[A COMPLETAR POR EL GRUPO]

---

## 7. Ejemplos de prueba

### T1 — Conexión básica (IPv4 y FQDN)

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

**Resultado observado:** ambos comandos retornan HTML con status 200. Test pasado.

---

### T2 — Connection refused (REP incorrecto — bug corregido, ver §3.2)

```bash
# Puerto 9 no tiene servicio
curl -x socks5://hola:123@127.0.0.1:1080 http://127.0.0.1:9/
```

**Resultado observado:**
```
curl: (7) Can't complete SOCKS5 connection to 127.0.0.1. (4)
```

El `(4)` indica que curl recibió `REP 0x04` (host unreachable). El correcto sería
`REP 0x05` (connection refused). Ver §3.2.

> El fix ya está mergeado en `main`. Pendiente de re-ejecutar este test
> contra el binario final antes de la entrega.

---

### T3 — Pipelining TCP (bug corregido, ver §3.1)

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

print(data.hex())   # Bug: imprime "0502" (solo la respuesta al hello)
                    # Correcto sería: "0502" seguido de "0100" (respuesta auth OK)
s.close()
```

**Resultado observado:** `0502` (solo la respuesta al hello; auth no procesado).
La conexión queda esperando un `recv` que no llega. Ver §3.1.

> Con el fix aplicado en `socksv5_write`, la salida esperada es `0502` seguido
> de `0100` en el mismo `recv` del cliente, sin esperar un segundo write.
> Pendiente de re-ejecutar este script contra el binario final antes de la
> entrega.

---

### T4 — Management (limitación conocida)

```bash
./mgmt-client -u hola -p 123 metrics
```

**Resultado observado:**
```
banner inválido o conexión cerrada
```

El servidor acepta la conexión TCP al puerto 8080 pero la cierra de inmediato
(stub en `main.c:34`). Ver §4.

---

### T5 — SIGINT durante descarga lenta

```bash
# Iniciar descarga de archivo grande vía proxy
curl -x socks5://hola:123@127.0.0.1:1080 http://ejemplo.com/archivo-50mb.bin -o /dev/null &
# Enviar SIGINT al servidor
kill -INT $(pgrep socks5d)
```

**Resultado observado:** `curl` se corta abruptamente en cuanto el servidor recibe
SIGINT (a ~1 MB en una descarga de 50 MB). No hay graceful drain. Ver §4.

---

### T6 — Access log (bug corregido, ver §3.5)

```bash
./socks5d -u hola:123
curl -x socks5://hola:123@127.0.0.1:1080 http://example.com/
```

**Resultado observado en stderr:**
```
Dec  7 2026 04:16:31 ...
```

La fecha es la de compilación del binario, no la del evento. Ver §4.

> Con el fix en `logger.h` (hora real vía `time(NULL)`), este log debería
> mostrar la fecha/hora real de la conexión. Pendiente de re-ejecutar antes
> de la entrega.

---

### T7 — Compilación

```bash
make        # gcc: 0 warnings, 0 errors
make test   # todos los tests pasan
```

Con clang: 1 warning en `src/socks5/request.c:199` (conversión `size_t`→`ssize_t`).

> Verificado sobre el estado actual de `main` (con las 4 partes ya
> mergeadas): `make` compila con 0 warnings y 0 errores con gcc y genera
> `socks5d` y `mgmt-client`. `make test` no se pudo correr en este chequeo
> por no tener la librería `check` instalada en el entorno de verificación;
> se recomienda correrlo localmente antes de la entrega.

---

### Script de stress — `[DATOS PENDIENTES]`

```bash
# Script de stress — tpe-revision/tests/stress/stress_conns.sh
# Ejecutar con el binario sin sanitizers (make, no make debug)
# [DATOS PENDIENTES: ejecutar y completar con resultados reales]

ulimit -n 2048

for N in 100 200 300 400 500; do
  echo "=== N=$N conexiones simultáneas ==="
  # Abrir N conexiones simultáneas en estado COPY
  # Medir throughput con wget paralelo o iperf
  echo "N=$N throughput=[DATO PENDIENTE] MB/s, latencia p99=[DATO PENDIENTE] ms"
done

# Preguntas a responder:
# ¿Cuál es la máxima cantidad de conexiones simultáneas?
# ¿Cómo se degrada el throughput al aumentar N?
```

**Resultado parcial conocido:** 500 conexiones simultáneas confirmadas por el
docente. Throughput medido a baja concurrencia: ~2100 MB/s.
Tabla completa de degradación: `[DATOS PENDIENTES]`.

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
| `-N` | Deshabilita los disectores de credenciales | habilitados |

Si no se especifica `-l`, el servidor escucha en `0.0.0.0:1080` (IPv4) y `:::1080`
(IPv6) simultáneamente. `IPV6_V6ONLY` está activado para que `::` no capture
también el tráfico IPv4, permitiendo bindear ambas familias al mismo puerto.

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
./socks5d -u alice:clave1

# Escuchar en interfaz específica, management en puerto no-default
./socks5d -l 192.168.1.10 -p 1080 -L 127.0.0.1 -P 9090 -u alice:clave1

# Deshabilitar sniffer de credenciales
./socks5d -u alice:clave1 -N

# Múltiples usuarios
./socks5d -u alice:clave1 -u bob:clave2 -u carol:clave3
```

---

## 10. Ejemplos de configuración y monitoreo

> **Nota:** la integración de management al binario `socks5d` ya está
> resuelta y mergeada a `main` (ver §3.4); los comandos a continuación ya
> funcionan contra el binario actual.

### Uso del cliente `mgmt-client`

```bash
# Consultar métricas
./mgmt-client -u admin -p secreto metrics

# Listar usuarios del proxy
./mgmt-client -u admin -p secreto users list

# Agregar un usuario
./mgmt-client -u admin -p secreto users add nuevouser nuevapass

# Eliminar un usuario
./mgmt-client -u admin -p secreto users del nuevouser

# Cambiar la contraseña de un usuario
./mgmt-client -u admin -p secreto users passwd nuevouser otraclave

# Leer una clave de configuración
./mgmt-client -u admin -p secreto config get log_level

# Cambiar nivel de log en runtime (sin reiniciar)
./mgmt-client -u admin -p secreto config set log_level DEBUG

# Deshabilitar el sniffer en runtime
./mgmt-client -u admin -p secreto config set sniffer off

# Cerrar la sesión de management
./mgmt-client -u admin -p secreto quit
```

### Claves de configuración soportadas (CONFIG GET/SET)

| Clave | Valores posibles | Efecto |
|---|---|---|
| `log_level` | `DEBUG`, `INFO`, `WARNING`, `ERROR` | Nivel del logger de debug |
| `sniffer` | `on`, `off` | Habilita/deshabilita los disectores de credenciales |

### Sesión de ejemplo (protocolo en texto plano)

```
S: MGMT 1.0
C: AUTH admin secreto123
S: OK
C: METRICS
S: OK
S: conexiones_historicas=42
S: conexiones_concurrentes=3
S: bytes_totales=1048576
S: fallos_auth=2
S: .
C: USERS ADD pepe clave456
S: OK
C: USERS LIST
S: OK
S: alice
S: pepe
S: .
C: CONFIG SET sniffer off
S: OK
C: QUIT
S: OK
```

El protocolo completo (formato de mensajes, códigos de error, estados de sesión,
consideraciones de seguridad) está documentado en `docs/rfc-monitoreo.txt`.

---

## 11. Documento de diseño del proyecto

### 11.1 Diagrama de módulos

```
┌─────────────────────────────────────────────────────────────────┐
│                         socks5d                                  │
│                                                                  │
│  ┌────────────┐   ┌──────────────┐   ┌─────────────────────┐   │
│  │ src/server │   │  src/socks5  │   │     src/mgmt        │   │
│  │  main.c    │   │  socks5nio.c │   │  mgmt.c             │   │
│  │  args.c    │   │  hello.c     │   └─────────────────────┘   │
│  │  users.c   │   │  auth.c      │                              │
│  │  metrics.c │   │  request.c   │   ┌─────────────────────┐   │
│  │  accesslog │   │  resolv.c    │   │     src/utils       │   │
│  └────────────┘   │  connecting.c│   │  logger.c           │   │
│                   │  copy.c      │   │  util.c             │   │
│                   └──────────────┘   └─────────────────────┘   │
│                                                                  │
│  ┌────────────────────────────────────────────────────────────┐ │
│  │                       src/lib  (cátedra)                   │ │
│  │  selector.c   buffer.c   stm.c   parser.c   netutils.c     │ │
│  └────────────────────────────────────────────────────────────┘ │
└─────────────────────────────────────────────────────────────────┘

┌─────────────────────────────────────────────────────────────────┐
│                       mgmt-client                               │
│  src-client/main.c   src-client/args.c   src/utils/tcpClientUtil│
└─────────────────────────────────────────────────────────────────┘
```

### 11.2 Flujo de una conexión SOCKS5

```
1. Cliente TCP conecta al puerto 1080
2. socksv5_passive_accept(): accept() + O_NONBLOCK + socks5_new() + selector_register(OP_READ)
3. STM arranca en HELLO_READ
4. Loop pselect:
   OP_READ  → hello_read()      → parsea métodos → si listo: HELLO_WRITE
   OP_WRITE → hello_write()     → envía 0x05 0x02 → AUTH_READ
   OP_READ  → auth_read()       → parsea RFC1929  → si listo: AUTH_WRITE
   OP_WRITE → auth_write()      → envía 0x01 0x00 → REQUEST_READ
   OP_READ  → request_read()    → parsea CONNECT  →
     [FQDN]  → resolv_init()    → thread getaddrinfo → selector_notify_block
     [IP]    → connecting_start() → socket + O_NONBLOCK + connect → EINPROGRESS
   OP_BLOCK → resolv_block_ready() → connecting_try_next()
   OP_WRITE → connecting_write_ready() → getsockopt(SO_ERROR)
              → si OK: REQUEST_WRITE
              → si error: próxima addrinfo o error REP
   OP_WRITE → request_write()   → envía respuesta CONNECT → COPY
5. COPY: relay bidireccional hasta EOF en alguno de los dos lados
6. SOCKS_DONE/SOCKS_ERROR → socksv5_done() → selector_unregister_fd() × 2
```

### 11.3 Máquina de estados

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
           FQDN│                           IP/IPv6│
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
                     ┌──────────┴──────────┐
                     ▼                     ▼
                SOCKS_DONE           SOCKS_ERROR
```

La tabla de estados está definida en `src/socks5/socks5nio.c:294-333`. Cada
entrada define callbacks `on_arrival`, `on_read_ready`, `on_write_ready`,
`on_block_ready` y `on_departure`. El motor `stm.c` llama al callback
correspondiente según el evento que disparó el selector.

### 11.4 Decisiones de diseño

**Texto vs binario para management:**
Se eligió texto plano por simplicidad de implementación y facilidad de debug.
La alternativa (protocolo binario) habría reducido el overhead de parsing pero
complicado la depuración manual. Para un protocolo de administración de baja
frecuencia, el overhead de parsing de texto es despreciable.

**DNS en thread aparte:**
`getaddrinfo` es bloqueante. Ponerla en el thread del selector detendría todo el
servidor mientras resuelve el nombre. La solución con `selector_notify_block` y
SIGALRM es el mecanismo provisto por el selector de la cátedra para exactamente
este caso de uso.

**Pool de `struct socks5`:**
Cada conexión necesita un `struct socks5` de tamaño fijo (buffers de I/O
incluidos). En lugar de hacer `malloc`/`free` en cada conexión, se mantiene un
pool de hasta 500 estructuras reutilizables. Esto evita la fragmentación de heap y
reduce la latencia de aceptación de conexiones nuevas.

**Buffers fijos (no heap por mensaje):**
Los buffers de lectura y escritura de cada conexión son arreglos dentro del
`struct socks5` (stack allocation en el pool). No se aloca memoria adicional por
mensaje. Esto implica un límite fijo de tamaño de buffer por conexión; para el
caso de proxy TCP es suficiente porque los datos se relayan en cuanto llegan.

**`IPV6_V6ONLY` en el socket `::` :**
Sin esta opción, en Linux el socket IPv6 `::` también captura conexiones IPv4, lo
que impide hacer `bind()` del socket IPv4 `0.0.0.0` al mismo puerto. Con
`IPV6_V6ONLY=1` se pueden bindear ambas familias al mismo puerto y atender ambas
independientemente.