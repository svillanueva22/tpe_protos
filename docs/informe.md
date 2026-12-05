# Informe — Proxy SOCKSv5

**Protocolos de Comunicación 2026/2 — ITBA — Grupo 14**
Salvador Fernando Villanueva, Manuel Blacker, Beltran Lanusse, Santiago Fernandez Pacheco.

> **Cómo se completa este archivo.** Las 11 secciones están en el orden que fija el enunciado
> (`docs/20262-r0.txt`). Cada sección dice quién la escribe. Las secciones compartidas (3, 4, 5, 7,
> 9, 10, 11) tienen un subtítulo por parte: **cada uno edita solo el suyo**, así git no genera
> conflictos. Lo que dice `_PENDIENTE (Parte X)_` falta escribirlo. Antes de entregar se borra
> este recuadro y se revisa que no quede ningún `PENDIENTE`.
>
> Partes: **A** = máquina de estados SOCKS, parsers de hello/auth/request. **B** = resolución,
> `connect` al origen y relay. **C** = usuarios, métricas, configuración, access log, sniffer,
> `main.c`, `args.c`, `Makefile`, README. **D** = protocolo de management y `mgmt-client`.

---

## 1. Índice

1. [Índice](#1-índice)
2. [Descripción detallada de los protocolos y aplicaciones](#2-descripción-detallada-de-los-protocolos-y-aplicaciones)
3. [Problemas encontrados durante el diseño y la implementación](#3-problemas-encontrados-durante-el-diseño-y-la-implementación)
4. [Limitaciones de la aplicación](#4-limitaciones-de-la-aplicación)
5. [Posibles extensiones](#5-posibles-extensiones)
6. [Conclusiones](#6-conclusiones)
7. [Ejemplos de prueba](#7-ejemplos-de-prueba)
8. [Guía de instalación](#8-guía-de-instalación)
9. [Instrucciones para la configuración](#9-instrucciones-para-la-configuración)
10. [Ejemplos de configuración y monitoreo](#10-ejemplos-de-configuración-y-monitoreo)
11. [Documento de diseño del proyecto](#11-documento-de-diseño-del-proyecto)

Materiales relacionados (ubicación completa en el `README.md`): protocolo de management en
`docs/mgmt-rfc.txt`; decisiones de la Parte C en `docs/decisiones-parte-c.md`; enunciado en
`docs/20262-r0.txt`.

---

## 2. Descripción detallada de los protocolos y aplicaciones

Dos aplicaciones: el servidor **`socks5d`** (proxy SOCKSv5 más servidor de management) y el cliente
**`mgmt-client`**. Tres protocolos: SOCKSv5, la autenticación usuario/contraseña de SOCKS y el
protocolo de management propio.

### 2.1 SOCKSv5 y autenticación RFC 1929 (Parte A)

_PENDIENTE (Parte A)._ Debe cubrir: mensajes de hello, selección de método (`0x02`, `0xFF` si no
hay método aceptable), subnegociación RFC 1929, request (`CMD`, `ATYP`, `DST.ADDR`, `DST.PORT`),
respuesta y códigos `REP` que usa el servidor, y cómo cada parser avanza byte a byte.

### 2.2 Conexión al origen y relay (Parte B)

_PENDIENTE (Parte B)._ Debe cubrir: resolución de nombres en un thread aparte, `connect` no
bloqueante, reintento con la siguiente dirección, mapeo de errores a `REP`, copia en los dos
sentidos y manejo de half-close.

### 2.3 Protocolo de management y `mgmt-client` (Parte D)

_PENDIENTE (Parte D)._ El documento completo del protocolo es `docs/mgmt-rfc.txt`; acá va un
resumen: protocolo de texto sobre TCP, un mensaje por línea, banner `MGMT 1.0`, `AUTH`, `METRICS`,
`USERS`, `CONFIG`, `QUIT`, códigos de error, y por qué se eligió texto sobre TCP. Además, cómo
funciona `mgmt-client` (subcomandos, códigos de salida).

### 2.4 Access log, métricas, usuarios y configuración (Parte C)

El servidor mantiene tres estados globales con API explícita y un registro de accesos:

- **Usuarios** (`src/server/users.c`): tabla en memoria de hasta 64 usuarios (nombre y contraseña
  de 1 a 255 bytes). Se carga con `-u` al arrancar (hasta 10) y se modifica en runtime por
  management (`USERS ADD/DEL/PASSWD`) sin reiniciar. La verificación compara con longitud
  explícita y en tiempo constante.
- **Métricas** (`src/server/metrics.c`): volátiles, solo del tráfico SOCKS. Conexiones históricas,
  concurrentes y pico; bytes en cada sentido y total; autenticaciones correctas y rechazadas;
  y un contador por cada código `REP` de `0x00` a `0x08`.
- **Configuración en runtime** (`src/server/config.c`): `connect_timeout`, `idle_timeout`,
  `sniffer` y `log_level` (ver sección 9).
- **Access log** (`src/server/accesslog.c`): una línea de texto por request y una por intento
  de autenticación fallido, pensada para `grep`. Formato (`clave=valor`, fecha ISO-8601 en UTC):

  ```
  2026-12-05T15:42:57Z event=request user=usuario client=192.0.2.7:51514 atyp=fqdn dest=example.com:80 ip=93.184.216.34 rep=0x00
  2026-12-05T15:43:10Z event=auth_fail user=intruso client=192.0.2.7:51520
  ```

  `atyp` es `ipv4`, `fqdn` o `ipv6` (lo pedido por el cliente), `dest` es el destino pedido, `ip`
  es la dirección a la que efectivamente se conectó (si hubo que probar varias, la que funcionó) y
  `rep` el código de respuesta. Con esto el administrador responde "¿quién se conectó a X y
  cuándo?": `grep 'dest=example.com' access.log`, o por IP con `grep 'ip=93.184.216.34'`. Se
  guardan nombre, IP y hora juntos porque una IP sola no identifica un sitio (CDN, hosting
  compartido).

  La contraseña **nunca** se registra. El usuario de un intento fallido se trunca a 255 bytes y los
  caracteres de control se reemplazan por `_`.
- **Sniffer de credenciales POP3** (`src/socks5/pop3_sniffer.c`, requerimiento 9, decisión D12):
  mira el tráfico hacia el puerto 110 (si `-N` o `CONFIG SET sniffer off` no lo deshabilitaron) y
  reconoce, de forma incremental, un `USER`/`PASS` confirmado por un `+OK` del servidor POP3, sin
  alterar los bytes que pasan por `COPY`. Es una máquina de 3 estados
  (`POP3_WAIT_USER → POP3_WAIT_PASS → POP3_WAIT_CONFIRM`) que mira un solo sentido del tráfico por
  vez; un `-ERR` descarta la contraseña capturada sin registrarla, y el sniffer vuelve a esperar
  un `USER` para capturar un reintento. La credencial confirmada se registra en el mismo access
  log (`event=pop3_capture user=<usuario del proxy> dest=<host>:<puerto> pop3_user=<u>
  pop3_pass=<p>`). _Falta cablearlo en `COPY` (Parte B): dos llamadas a `pop3_sniffer_feed` y una
  a `pop3_sniffer_init` al entrar a ese estado, sin cambiar la API del sniffer._

---

## 3. Problemas encontrados durante el diseño y la implementación

### Parte A

_PENDIENTE (Parte A)._

### Parte B

_PENDIENTE (Parte B)._

### Parte C

- **Límite de `select()`.** El selector de la cátedra usa `select()`, con tope `FD_SETSIZE` = 1024.
  Cada conexión SOCKS usa 2 fds (cliente y origen), más los sockets pasivos de SOCKS y de management.
  Por eso el pool de conexiones se acota en 500 y hay que cerrar `stdin` al arrancar.
- **Tres claves de configuración que no hacían nada.** Al integrar, `connect_timeout`,
  `idle_timeout` y `buffer_size` se podían cambiar por management pero no tenían efecto: un
  `connect()` a una IP que no responde quedaba colgado hasta que el kernel se rendía, y como cada
  conexión consume fds, pocos destinos colgados agotaban el servidor. Se implementaron los dos
  timeouts reales (decisión D10) y se quitó `buffer_size`, que exige buffers de tamaño variable.
- **Se perdía el `errno` del `connect()` asíncrono.** Una falla de conexión (`ECONNREFUSED`,
  `ETIMEDOUT`) terminaba respondiendo `REP 0x04` en vez de `0x05`/`0x06`, porque el error se leía
  después de que otra llamada lo pisara. Se detectó con las pruebas de integración y se corrigió
  guardando el error en la conexión (`origin_err`).
- **Contraseñas con `0x00` embebido.** RFC 1929 permite cualquier byte en `UNAME`/`PASSWD`. Con
  `strlen`, `pass\0xyz` se veía como `pass`, y el access log mostraba un usuario distinto del que
  llegó. Se pasaron los largos reales (`ulen`/`plen`) desde el parser (decisión D5).
- **Un listado que se confunde con el protocolo.** Un usuario llamado `.` (posible con `-u .:x`)
  era idéntico al terminador del listado de `USERS LIST`. Se resolvió con *dot-stuffing* como en
  POP3 (decisión D9).
- **El log no puede bloquear al selector.** Escribir a disco desde el thread del selector es una
  llamada potencialmente bloqueante. Se evaluaron tres opciones y se eligió un buffer con un
  volcado por vuelta del selector (decisión D1); queda documentado como limitación (sección 4).
- **Entorno de desarrollo.** El desarrollo en Windows no tiene toolchain de C: se compila y se
  prueba en WSL1, que emula la red. Algunos escenarios de red (un destino que deja el `connect()`
  colgado) no se pueden reproducir ahí; el script de timeouts los saltea con un aviso `SKIP` en
  vez de fallar.
- **Detalles de C11.** `-std=c11` oculta funciones POSIX (`getaddrinfo`, `sigaction`,
  `clock_gettime`, etc.): se compila con `-D_POSIX_C_SOURCE=200112L`. `strnlen` queda oculta con
  ese valor, y se usó `memchr`. La macro `log()` de `logger.h` choca con `log()` de `<math.h>`.

### Parte D

_PENDIENTE (Parte D)._

---

## 4. Limitaciones de la aplicación

### Parte A

_PENDIENTE (Parte A)._

### Parte B

_PENDIENTE (Parte B)._ (Incluir el máximo real de conexiones simultáneas medido y la degradación
del throughput.)

### Parte C

1. **Máximo de conexiones.** El tope es `FD_SETSIZE` (1024 fds) y el servidor acepta hasta 500
   conexiones SOCKS simultáneas (2 fds cada una).
2. **El access log puede bloquear.** Se escribe con un buffer y un volcado por vuelta del
   selector. Escribir a un archivo regular casi nunca bloquea, pero no está garantizado: un disco
   o un NFS colgado frenaría al selector (decisión D1).
3. **Pérdida ante `kill -9`.** Lo que esté en el buffer del log (a lo sumo una vuelta del
   selector, que despierta al menos una vez por segundo) se pierde si el proceso muere sin cerrar
   limpio. Con `SIGINT`/`SIGTERM` se vuelca todo.
4. **El log lo puede inflar un anónimo.** Los intentos de autenticación fallidos generan líneas
   sin que el atacante esté autenticado, y no hay límite de tasa. El tamaño de cada línea sí está
   acotado.
5. **`user=` puede contener una contraseña** si alguien la escribió en el campo de usuario. Se
   trunca y se limpia, pero ese dato queda en el archivo (decisión D3).
6. **Sin rotación.** El archivo se abre al arrancar con `-A` y no se reabre en runtime.
7. **Datos volátiles.** Métricas y usuarios viven solo en memoria: se pierden al reiniciar. Los
   usuarios dados de alta por management no se guardan; al arrancar se vuelve a los de `-u`.
8. **Credenciales de management.** `-a user:pass` (igual que `-u`) queda visible en `argv`
   (`ps`), y el protocolo viaja en texto plano: se asume una interfaz de confianza. Por eso, sin
   `-a`, el servidor solo arranca con el administrador por defecto si management escucha en
   loopback (decisión D8). `::ffff:127.0.0.1` no se considera loopback.
9. **Tope de usuarios.** 64 en la tabla; `-u` admite 10.
10. **Timeouts.** La resolución de nombres no tiene timeout propio (la acota el resolver de libc);
    las conexiones de management no tienen timeout de inactividad; la granularidad es de 1
    segundo (un timeout de `N` s corta entre `N` y `N + 1`). El `idle_timeout` por defecto de 300
    s corta sesiones largas y quietas, y se sube o se desactiva (`0`) por management.
11. **Sin contrapresión en management.** Un cliente que manda muchos comandos sin leer las
    respuestas puede llenar el buffer de salida de su conexión; hoy se trunca con un log de
    error en vez de frenarlo (decisión D9).
12. **Una IP no identifica un sitio.** Con CDNs o hosting compartido muchos sitios comparten IP;
    por eso el log guarda también el nombre pedido y la hora (decisión D2).
13. **Sniffer POP3 sin cablear todavía.** La lógica (`pop3_sniffer.c`) está implementada y
    probada en aislamiento (decisión D12), pero nadie la llama aún desde `COPY`: falta que la
    Parte B agregue las dos llamadas a `pop3_sniffer_feed`.
14. **El sniffer no soporta *pipelining*** (varios comandos POP3 sin esperar cada respuesta) ni
    dos intentos de login superpuestos en la misma conexión: asume un comando esperando una
    respuesta por vez, que es como hablan los clientes reales (decisión D12).

### Parte D

_PENDIENTE (Parte D)._

---

## 5. Posibles extensiones

### Parte A

_PENDIENTE (Parte A)._

### Parte B

_PENDIENTE (Parte B)._

### Parte C

- **Thread de log.** Un thread que solo escriba el log desde una cola permitiría afirmar que el
  selector nunca se bloquea por el disco. Cambia solo `accesslog.c` (decisión D1).
- **Rotación de logs** reabriendo el archivo por una señal o un comando de management.
- **Consulta del access log por management**: devolver la ruta del archivo o las últimas `N`
  líneas.
- **Buffers de tamaño configurable** (`buffer_size`): exige buffers variables por conexión y un
  pool que los contemple (decisión D10).
- **Métricas por usuario** (consumo, conexiones) en lugar de una línea de cierre en el log.
- **Persistencia de usuarios** y de la configuración entre reinicios.
- **Timeout de resolución de nombres** y de inactividad en management.
- **`USERS LIST` por partes** para no depender del buffer de salida.
- **Límite de tasa** para intentos de autenticación fallidos.
- **Cifrado del canal de management** (TLS) en lugar de confiar en la red.
- **Hora local con offset** en el access log (hoy UTC).

### Parte D

_PENDIENTE (Parte D)._

---

## 6. Conclusiones

_PENDIENTE (Parte C; se escribe al final, cuando todas las demás secciones estén completas)._

---

## 7. Ejemplos de prueba

### Parte A

_PENDIENTE (Parte A)._ (Tests unitarios de los parsers alimentados de a 1 byte, mensajes
inválidos.)

### Parte B

_PENDIENTE (Parte B)._ (Casos de conexión: IPv4, IPv6, FQDN, FQDN con una IP muerta, `REP 0x05`;
pruebas de stress con 500 clientes, sin ASan, con tablas o gráficos.)

### Parte C

**Tests unitarios.** `make test` compila y corre todos los `test/*_test.c` con Check (16 suites:
6 de la cátedra y 10 de las partes: hello, auth, request, usuarios, métricas, configuración,
access log, formato de `METRICS`, parser de management y sniffer). Si una falla, `make` falla.

**Pruebas de humo contra un servidor real.** `make smoke` levanta `socks5d` y verifica de punta a
punta:

- `test/mgmt_smoke.sh`: `AUTH`, `USERS ADD/DEL/LIST/PASSWD`, `CONFIG GET/SET`,
  `METRICS`, que un usuario dado de alta por management pueda usar el proxy sin reiniciar,
  `USERS_FULL` al pasar de 64 usuarios y el escape del punto en `USERS LIST`. Usa `bash`
  (`/dev/tcp`) y `curl`.
- `test/timeouts_smoke.py`: un cliente mudo se corta a los ~2 s con
  `idle_timeout 2`; en `COPY` se corta ~3 s después del último byte y no antes si hay tráfico;
  `idle_timeout 0` lo desactiva; un destino que no responde da `REP 0x06` en ~2 s con
  `connect_timeout 2`; bajar el timeout en caliente alcanza a un `connect()` en curso; no quedan
  conexiones contadas como abiertas; y el access log registra `rep=0x06`. Si el sistema no
  puede dejar un `connect()` colgado (por ejemplo WSL1), ese escenario se saltea con `SKIP`.

Ambos corren también con los binarios de `make debug` (ASan + UBSan):
`SOCKS5D=./socks5d-debug MGMT_CLIENT=./mgmt-client-debug bash test/mgmt_smoke.sh`. Cerrando con
`SIGINT` no hubo reportes ni leaks.

**Pruebas manuales con `curl`:**

```sh
./socks5d -u usuario:clave &
curl -v --socks5-hostname usuario:clave@127.0.0.1:1080 http://example.com/    # FQDN
curl -v --socks5 usuario:clave@127.0.0.1:1080 http://[::1]:8000/              # IPv6
curl -v --socks5-hostname usuario:clave@127.0.0.1:1080 http://localhost:9/    # rep=0x05
curl -v --socks5-hostname usuario:mala@127.0.0.1:1080 http://example.com/     # event=auth_fail
```

Después, `cat access.log` muestra una línea por cada intento.

**Sniffer POP3:** `test/pop3_sniffer_test.c` prueba el parser aislado, alimentado byte a byte en
los dos sentidos: captura confirmada por `+OK`, `-ERR` que no loguea nada, reintento después de
un login rechazado, comandos ignorados antes del primer `USER`, un segundo `USER` sin `PASS` que
reemplaza al primero, un nombre más largo que el buffer interno (se descarta sin romper el
intento siguiente) y que `pop3_sniffer_feed` no hace nada si no se inicializó. `test/accesslog_test.c`
prueba el formato de la línea `event=pop3_capture`. _Falta la prueba de punta a punta contra un
servidor POP3 real: depende de que la Parte B cablee el sniffer en `COPY`._

### Parte D

_PENDIENTE (Parte D)._ (Ejemplos de sesión de management y de uso de `mgmt-client`.)

---

## 8. Guía de instalación

No hace falta un instalador: se compila desde el repositorio.

**Requisitos.** Linux (probado en Ubuntu sobre WSL1; también debería compilar en macOS) con:

- `gcc` o `clang` con soporte de C11, y `make`.
- La biblioteca [Check](https://libcheck.github.io/check/) y `pkg-config`, para los tests.
- Para `make smoke`: `bash`, `curl` y `python3`.

```sh
# Debian / Ubuntu
sudo apt install build-essential check pkg-config curl python3

# macOS (Homebrew)
brew install check pkg-config
```

**Compilación.**

```sh
git clone <url-del-repositorio> tpe_protos
cd tpe_protos
make            # compila socks5d y mgmt-client en la raíz del repo
make test       # tests unitarios
make smoke      # pruebas de humo contra un servidor real
make clean      # borra build/ y los binarios
```

`make debug` compila `socks5d-debug` y `mgmt-client-debug` con AddressSanitizer y UBSan. Los
binarios de las pruebas de stress y de rendimiento son siempre los de `make` (sin sanitizers, que
cambian el uso de memoria y de fds). Flags: `-std=c11 -Wall -Wextra -pedantic -g
-D_POSIX_C_SOURCE=200112L -pthread`. Compila sin warnings.

**Resultado.** Los binarios quedan en la raíz del repositorio: `./socks5d` y `./mgmt-client`.

**Antes de probar con muchas conexiones**, subir el límite de descriptores del shell:
`ulimit -n 4096` (en macOS el default es 256).

---

## 9. Instrucciones para la configuración

La configuración se hace en dos momentos: por **línea de comandos** al arrancar y por el
**protocolo de management** en runtime, sin reiniciar.

### 9.1 Línea de comandos de `socks5d`

| Opción | Significado | Default |
|--------|-------------|---------|
| `-h` | imprime la ayuda y termina | |
| `-v` | imprime la versión y termina | |
| `-l <addr>` | dirección donde escucha SOCKS | `0.0.0.0` y `::` |
| `-p <port>` | puerto SOCKS | `1080` |
| `-L <addr>` | dirección donde escucha management | `127.0.0.1` |
| `-P <port>` | puerto de management | `8080` |
| `-a <user>:<pass>` | administrador de management (sin espacios, hasta 100 bytes cada uno) | `admin:admin`, solo si management escucha en loopback |
| `-u <user>:<pass>` | usuario del proxy (se puede repetir, hasta 10) | |
| `-A <archivo>` | archivo del access log; si no se puede abrir, el servidor no arranca | `access.log` en el directorio actual |
| `-N` | deshabilita los disectores (sniffer de credenciales) | habilitados |

- Si management escucha en una dirección que no es loopback, `-a` es obligatorio. Con el
  administrador por defecto el servidor avisa al arrancar que conviene cambiarlo.
- `-A` solo define el archivo al arrancar.
- Se termina con `SIGINT` o `SIGTERM`, que cierran todo de forma ordenada y vuelcan el log.

### 9.2 `mgmt-client`

```sh
./mgmt-client [-L addr] [-P port] -u usuario -p password <subcomando> [args...]
```

`-L` y `-P` apuntan al servidor de management (`127.0.0.1:8080` por defecto); `-u` y `-p` son las
credenciales del administrador, y son obligatorias. Subcomandos: `metrics`, `users list`,
`users add <u> <p>`, `users del <u>`, `users passwd <u> <p>`, `config get <clave>`,
`config set <clave> <valor>`.

### 9.3 Claves de configuración en runtime

| Clave | Valores | Por defecto | Efecto |
|-------|---------|-------------|--------|
| `connect_timeout` | 1 a 300 (segundos) | 10 | Tiempo máximo del `connect()` al origen **por cada dirección**. Si vence se prueba la siguiente; si no quedan, `REP 0x06`. Se aplica también a los `connect()` en curso. |
| `idle_timeout` | 0 a 86400 (segundos) | 300 | Se cierra la conexión SOCKS sin tráfico por ese tiempo; `0` = nunca. No cuenta durante la resolución ni el `connect()`. |
| `sniffer` | `on` / `off` | `on` (salvo `-N`) | Activa o desactiva el sniffer de credenciales POP3. |
| `log_level` | `DEBUG` / `INFO` / `ERROR` / `FATAL` | `INFO` | Nivel mínimo del log de depuración (stderr). |

Los enteros son solo dígitos decimales; `on`/`off` y los niveles no distinguen mayúsculas; un
valor inválido responde `ERR INVALID_ARGS` y no cambia nada.

### 9.4 Usuarios

Se cargan con `-u` al arrancar (hasta 10) y se administran en runtime con `users add`, `users del`
y `users passwd` (hasta 64 en total). Los cambios valen de inmediato para las próximas
autenticaciones y no se guardan al reiniciar.

---

## 10. Ejemplos de configuración y monitoreo

### Parte A / B

_PENDIENTE si corresponde._

### Parte C

Levantar el servidor con dos usuarios, un administrador propio y el log en otra ruta:

```sh
./socks5d -u alice:secret -u bob:1234 -a root:contra -A /var/log/socks5d/access.log
```

Monitoreo con `mgmt-client`:

```sh
./mgmt-client -u root -p contra metrics            # métricas (ver abajo)
./mgmt-client -u root -p contra users list         # usuarios dados de alta
./mgmt-client -u root -p contra users add carol 5678
./mgmt-client -u root -p contra config get idle_timeout
./mgmt-client -u root -p contra config set idle_timeout 60
```

`metrics` devuelve una línea `clave=valor` por métrica: `conexiones_historicas`,
`conexiones_concurrentes`, `conexiones_pico`, `bytes_cliente_a_origen`, `bytes_origen_a_cliente`,
`bytes_totales`, `auth_ok`, `fallos_auth` y `rep_0x00` … `rep_0x08`.

Consultas típicas sobre el access log:

```sh
grep 'dest=example.com' access.log       # ¿quién se conectó a example.com y cuándo?
grep 'ip=93.184.216.34' access.log       # lo mismo, a partir de la IP de la queja
grep 'user=alice' access.log             # todo lo que hizo o intentó alice
grep 'event=auth_fail' access.log        # intentos de autenticación fallidos
grep -v 'rep=0x00' access.log            # requests que fallaron
```

### Parte D

_PENDIENTE (Parte D)._ (Sesión de ejemplo a mano con `nc 127.0.0.1 8080`.)

---

## 11. Documento de diseño del proyecto

### 11.1 Visión general

`socks5d` es un único proceso de un solo thread que multiplexa con `select()` (selector de la
cátedra, `src/lib/selector.c`) los sockets pasivos de SOCKS (IPv4 e IPv6) y de management, y todas
las conexiones. Las únicas operaciones bloqueantes (`getaddrinfo`) corren en un thread aparte que
avisa al selector con `selector_notify_block`. Toda E/S es no bloqueante, con lecturas y escrituras
parciales.

```
main → parse_args → config/users/metrics/mgmt/accesslog init
     → sockets pasivos (SOCKS y management, IPv4 e IPv6, no bloqueantes)
     → loop selector_select(): accesslog_flush() y socksv5_check_timeouts() por vuelta
     → SIGINT/SIGTERM → cierre ordenado (se vuelca el log, se liberan pools)
```

### 11.2 Arquitectura no bloqueante, máquina de estados y parsers (Partes A y B)

_PENDIENTE (Partes A y B)._ Debe incluir: la máquina de estados de una conexión SOCKS
(`HELLO_READ → … → COPY → DONE`, y `ERROR`), el pool de `struct socks5` con contador de
referencias, los parsers incrementales, el `COPY` con half-close y la interacción con el thread
de `getaddrinfo`.

### 11.3 Protocolo de management (Parte D)

_PENDIENTE (Parte D)._ Diseño del servidor de management en el mismo selector (parser incremental,
buffers de salida, escrituras parciales) y del cliente.

### 11.4 Estado del servidor, logs y timeouts (Parte C)

**Módulos y límites.** Los estados globales viven en módulos con API explícita, sin `extern`
sueltos:

| Módulo | Responsabilidad |
|--------|-----------------|
| `src/server/main.c`, `args.c` | arranque, sockets pasivos, loop del selector, opciones de línea de comandos |
| `src/server/users.c` | tabla de usuarios y verificación en tiempo constante |
| `src/server/metrics.c` | contadores; entrega un snapshot, sin formato |
| `src/server/config.c` | valores en runtime y API de texto (`config_get_str`/`config_set_str`) |
| `src/server/accesslog.c` | formato y escritura del access log |
| `src/socks5/pop3_sniffer.c` | sniffer de credenciales POP3 (2ª entrega) |

**Quién formatea qué.** La configuración valida rangos y formatos junto al estado y expone texto,
así que `mgmt.c` solo traduce el resultado a `OK`/`ERR` (D6). Las métricas solo entregan números;
armar el texto de `METRICS` es presentación del protocolo y le toca a management (D7).

**Access log sin frenar al selector.** El log se acumula en un buffer de stdio de 16 KiB y `main`
lo vuelca una vez por vuelta (`accesslog_flush`). Se descartaron una cola con un fd no bloqueante
(`O_NONBLOCK` no hace nada sobre archivos regulares y `select()` siempre los da por listos) y un
thread de log (más sincronización en un servidor de un solo thread). La API pública es idéntica
en las tres, por lo que se puede cambiar sin tocar el resto (D1).

**Timeouts.** `struct socks5` se enlaza en una lista doble de conexiones activas y guarda
`last_activity` y `connect_started` (reloj monotónico). Después de cada `selector_select`, `main`
llama a `socksv5_check_timeouts()`, que trabaja como mucho una vez por segundo (el timeout del
selector es de 1 s para que despierte aunque no haya tráfico): recorrer a lo sumo 500 conexiones
por segundo es barato. Un `connect()` vencido se trata como `ETIMEDOUT` de una dirección: se prueba
la siguiente o se responde `REP 0x06`. Para forzar esa transición fuera de un evento de E/S se
agregó `stm_force_state()` a `stm.c`. Los valores se leen de la configuración en cada barrido, así
que un cambio por management vale de inmediato (D10).

**Administrador y usuarios.** El administrador de management se define con `-a`; el default
`admin:admin` solo se acepta si management escucha en loopback (D8). Management usa la tabla de
usuarios real, con `ERR USERS_FULL` al llenarla (D9).

**Decisiones de diseño.** Cada una está registrada con contexto, opciones y porqué en
`docs/decisiones-parte-c.md`:

| # | Decisión | Elegido |
|---|----------|---------|
| D1 | E/S del access log | Archivo con buffer, un volcado por vuelta del selector |
| D2 | Qué IP registra | `ip=` con la IP realmente usada, además de `dest=` |
| D3 | Intentos de auth fallidos | Línea `event=auth_fail` en el mismo access log |
| D4 | Firma de `accesslog_write` | Recibe `const struct request *` y la IP destino |
| D5 | Largos en la auth | El parser guarda `ulen`/`plen`; `users_check` los usa |
| D6 | Texto ↔ valores de `config` | `config.c` expone `config_get_str`/`config_set_str` |
| D7 | Formato de `METRICS` | Claves en español, armadas por `mgmt.c` desde el snapshot |
| D8 | Credenciales del administrador | `-a`; `admin:admin` solo en loopback |
| D9 | `USERS` en management | `ERR USERS_FULL` y buffer para el peor `LIST` |
| D10 | Timeouts | Barrido de 1 vez por segundo; `buffer_size` fuera de la config |
| D11 | Ruta del access log | `-A <archivo>`; si no abre, el servidor no arranca |
