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

> _Borrador de C a partir del código (`src/socks5/hello.*`, `auth.*`, `request.*`): revisen,
> corrijan y agreguen lo que les parezca (sobre todo lo que no se ve leyendo el código, como
> decisiones de diseño que tomaron y problemas que vivieron) antes de la defensa._

El handshake de una conexión tiene tres mensajes, cada uno con su propio parser incremental
(`*_parser_init`, `*_parser_feed(byte)`, `*_is_done`, `*_error`, `*_close`), alimentado byte a
byte por `request_consume`/`hello_consume`/`auth_consume` desde el buffer de lectura: ninguno
asume que el mensaje llega entero de una vez.

**HELLO (RFC 1928 §3).** `VER NMETHODS METHODS[NMETHODS]`. El parser llama a
`on_authentication_method` una vez por cada método que ofrece el cliente; el servidor solo
acepta `0x02` (usuario/contraseña, RFC 1929) y descarta el resto, incluido `0x00` (sin
autenticación): el TP exige autenticar, así que "sin auth" nunca es aceptable aunque el cliente
lo ofrezca. Si ningún método ofrecido es `0x02` (o `NMETHODS` es 0), la respuesta es
`VER 0xFF` y el servidor cierra la conexión (RFC 1928 §3 pide que el cliente cierre con `0xFF`;
acá se cierra directamente desde el servidor).

**AUTH (RFC 1929).** `VER ULEN UNAME PLEN PASSWD` → `VER STATUS`. `ULEN`/`PLEN` son el largo real
de cada campo (1 a 255; `0` es inválido y el parser lo rechaza con `auth_error_invalid_length`).
El parser guarda el largo real (`ulen`/`plen`) además de dejar `username`/`password` terminados
en `'\0'`, porque el RFC permite un byte `0x00` dentro del campo y un `strlen` lo recortaría ahí
(decisión conjunta con la Parte C, D5 en `docs/decisiones-parte-c.md`): `users_check` compara con
esos largos, no con `strlen`. Las credenciales se verifican contra la tabla de usuarios
(`users_check`, Parte C) y se borran de memoria al cerrar el parser (`auth_parser_close`).
Un fallo responde `STATUS ≠ 0x00` y el servidor cierra la conexión (no hay reintento).

**REQUEST (RFC 1928 §4).** `VER CMD RSV ATYP DST.ADDR DST.PORT`. Soporta `ATYP` IPv4, IPv6 y
`DOMAINNAME` (con su largo de 1 byte antes del nombre; largo `0` es inválido). Solo se acepta
`CMD = CONNECT`; `BIND`/`UDP ASSOCIATE` responden `REP 0x07` sin intentar nada. Un `ATYP`
desconocido responde `REP 0x08`. El mapeo completo de errores a `REP` (éxito, `ENETUNREACH`,
`EHOSTUNREACH`, `ECONNREFUSED`, `ETIMEDOUT`, sin memoria, etc.) está en `AGENTS.md` §5.3 y lo
aplican la Parte B (al conectar) y `socksv5_request_reply` (que además escribe el access log y
las métricas antes de mandar la respuesta: decisión D4 de la Parte C).

**Versionado y validación.** Los tres parsers rechazan `VER` distinto de `0x05` (SOCKS) o `0x01`
(RFC 1929). Todos se prueban alimentados byte a byte en `test/hello_test.c`, `auth_test.c` y
`request_test.c`, con mensajes válidos e inválidos.

### 2.2 Conexión al origen y relay (Parte B)

> _Borrador de C a partir del código (`src/socks5/resolv.*`, `connecting.*`, `copy.*`): revisen
> y agreguen lo que les parezca antes de la defensa._

**Resolución de nombres (`resolv.c`).** Si el `ATYP` del request es `DOMAINNAME`, `resolv_init`
lanza un thread (`pthread_create`, detached) que corre `getaddrinfo(nombre, puerto, …)` con
`AF_UNSPEC` (resuelve a IPv4 o IPv6, lo que haya) y, al terminar, llama a
`selector_notify_block` para despertar al selector; la conexión queda en `REQUEST_RESOLV` con
interés `OP_NOOP` mientras tanto. El thread solo escribe su propio resultado
(`s->origin_resolution`) y no toca nada más compartido, como pide `AGENTS.md` §3. La conexión se
referencia (`socks5_ref`) antes de lanzar el thread para que no se libere si el cliente se cae
mientras se resuelve; `resolv_block_ready` la desreferencia al volver.

**`connect()` no bloqueante y reintento (`connecting.c`, requerimiento 4).** Si el `ATYP` ya era
una IP literal, `connecting_start` arma un único `addrinfo` con `getaddrinfo` numérico
(`AI_NUMERICHOST`); si fue un FQDN, `connecting_try_next` ya tiene la lista que devolvió
`getaddrinfo`. Por cada dirección: `socket` + `selector_fd_set_nio` (no bloqueante) + `connect`.
Si devuelve `EINPROGRESS`, el fd de origen se registra con `OP_WRITE` y la conexión pasa a
`REQUEST_CONNECTING`; al despertar (`connecting_write_ready`), `getsockopt(SO_ERROR)` dice si
conectó o falló. Un fallo (de cualquier tipo: `connect()` sincrónico, error asíncrono, o el
timeout de la Parte C vía `connecting_timeout`) cierra ese socket y prueba la siguiente dirección
de la lista (`connecting_failed` → `connecting_try_next`); si no quedan más, se responde el `REP`
que corresponde al último error (`errno_to_reply`: `ENETUNREACH`→`0x03`, `EHOSTUNREACH`→`0x04`,
`ECONNREFUSED`→`0x05`, `ETIMEDOUT`→`0x06`, cualquier otro→`0x01`).

**Relay en los dos sentidos (`copy.c`).** `struct copy` describe un sentido (su `fd`, el buffer
de lectura y el de escritura, el `copy` del otro sentido y el interés combinado `duplex`);
`copy_arrival` arma los dos (cliente→origen y origen→cliente, comparten los mismos dos buffers
cruzados) y fija el interés inicial de cada fd. En cada lectura (`copy_read_ready`) se avanza el
buffer propio y, si hay datos, se agrega `OP_WRITE` al interés del *otro* lado; en cada escritura
(`copy_write_ready`) se consume el buffer y se quita `OP_WRITE` si se vació. Un `recv` que
devuelve `0` o error (no `EAGAIN`/`EWOULDBLOCK`/`EINTR`) apaga `OP_READ` de ese lado y, si no
queda nada para mandarle al otro, le hace `shutdown(SHUT_WR)` (half-close): el otro lado se
entera cuando su propio `recv` también devuelve `0`. La conexión completa termina
(`SOCKS_DONE`) cuando los dos sentidos quedan en `OP_NOOP`. Cada lectura exitosa suma a las
métricas de bytes (`metrics_bytes`, Parte C) en el sentido que corresponde.

**Dueño de la conexión.** Un `struct socks5` por conexión, de un pool de reuso de hasta 500 (el
límite del requerimiento 1), con contador de referencias (`references`): lo referencian el fd
del cliente, el fd de origen y, mientras corre, el thread de resolución.

### 2.3 Protocolo de management y `mgmt-client` (Parte D)

> _Borrador de C a partir del código (`src/mgmt/mgmt.c`, `mgmt_parse.c`, `src-client/`): revisen
> y agreguen lo que les parezca (sobre todo el porqué de las decisiones de diseño) antes de la
> defensa. El documento completo y detallado, estilo RFC, es `docs/mgmt-rfc.txt`; esto es un
> resumen para el informe._

Protocolo de texto sobre TCP, un comando por línea terminada en `\n`, atendido por el mismo
selector que SOCKS (su propio `fd_handler`, sin bloquear). Al aceptar la conexión el servidor
manda `MGMT 1.0\n`; el único comando válido antes de `AUTH <usuario> <password>` es el propio
`AUTH` (comparación en tiempo constante, `ct_equal`, para no filtrar por tiempo cuál de los dos
campos falló). Comandos post-autenticación: `METRICS` (una línea `clave=valor` por métrica,
formato en decisión D7 de la Parte C), `USERS LIST/ADD/DEL/PASSWD`, `CONFIG GET/SET` (claves de
la Parte C, decisión D6), `ACCESSLOG [n]` (últimas `n` líneas del access log, ver 2.4) y `QUIT`. Las respuestas son `OK [payload]` o, para listados,
`OK` seguido de una línea por ítem y una línea `.` de cierre (como POP3); los errores son
`ERR <CÓDIGO> <mensaje>`.

**Parser incremental.** `mgmt_line_buffer` arma una línea byte a byte (hasta `MGMT_LINE_MAX` =
256 bytes; una línea más larga se descarta con `ERR INVALID_ARGS`) y `mgmt_parse_command` la
tokeniza por espacios (hasta 4 tokens). El buffer de salida de cada conexión es fijo y
dimensionado para el peor `USERS LIST` o `ACCESSLOG` sin truncar (decisión D9 de la Parte C); se escribe con
`OP_WRITE` y E/S parcial, igual que el camino de datos de SOCKS.

**`mgmt-client`.** Conecta (bloqueante: no es parte del camino caliente del servidor), valida el
banner, manda `AUTH` con las credenciales de `-u`/`-p`, y traduce un único subcomando de línea de
comandos (`metrics`, `accesslog [n]`, `users list/add/del/passwd`, `config get/set`) al comando de texto
correspondiente. Distingue con el código de salida si el fallo fue de red, de autenticación, del
servidor o de uso (`EXIT_CONN_ERROR`, `EXIT_AUTH_ERROR`, `EXIT_SERVER_ERROR`, `EXIT_USAGE_ERROR`).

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
  Las últimas 64 líneas quedan además en memoria (arreglo circular en `accesslog.c`) y se
  consultan por management con `ACCESSLOG [n]` / `mgmt-client … accesslog [n]`, sin acceso al
  archivo del servidor. El registro completo sigue siendo el archivo.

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

> _Borrador de C a partir de los comentarios `// FIX:` que dejó B en el código (regla 6 de
> `AGENTS.md`: corregir algo del esqueleto de la cátedra se marca así, con el motivo). Salva,
> agregá el resto de lo que te acuerdes (sobre todo nada quedó en comentarios: cómo decidiste
> probar las direcciones de un FQDN en orden, timeouts del kernel al not conectar, etc.)._

- **El pool de conexiones no restaba el contador al reusar una.** El esqueleto de la cátedra
  sacaba una `struct socks5` del pool de reuso sin decrementar `pool_size`, así que el conteo de
  libres quedaba mal y, con el tiempo, el pool se habría quedado "lleno" de forma incorrecta
  (`src/socks5/socks5nio.c`, función `socks5_new`).
- **La resolución de nombres (`getaddrinfo`) se liberaba tarde.** El esqueleto solo hacía
  `freeaddrinfo` cuando la conexión salía del pool para siempre (`socksv5_pool_destroy`), no en
  cada reuso: con el pool reusando conexiones, cada reuso perdía (leak) la resolución anterior
  (`socks5_unref`).
- **Un fd no registrado hacía `abort()` al intentar cerrarlo**, en vez de simplemente cerrarse.
  Con los timeouts de la Parte C (D10) o un cierre en un momento inesperado, eso habría tirado
  abajo el servidor entero por una sola conexión (`socksv5_done`).
- **Se perdía el `errno` real de un `connect()` que fallaba.** Al agotarse las direcciones de un
  FQDN, se respondía siempre `EHOSTUNREACH` (`REP 0x04`) en vez del error real
  (`ECONNREFUSED`→`0x05`, `ETIMEDOUT`→`0x06`), porque el error se leía recién al final y para
  entonces ya lo había pisado otra llamada. Se corrigió guardando el error en la conexión
  (`s->origin_err`) apenas falla cada intento (`connecting.c`; fix cruzado con la Parte C, que lo
  encontró probando los códigos `REP`).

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

> _Borrador de C a partir del código; Beltrán, agregá/corregí lo que te parezca._

1. **Un solo método de autenticación.** El servidor solo acepta `0x02` (usuario/contraseña);
   no implementa `GSSAPI` (`0x01`) ni ningún otro método de RFC 1928. Es a propósito: el
   requerimiento 2 pide autenticar siempre, así que "sin autenticación" (`0x00`) tampoco se
   acepta aunque el cliente lo ofrezca.
2. **Sin reintento de credenciales.** RFC 1929 obliga a cerrar la conexión si falla la auth
   (no es una limitación propia, lo pide el RFC), pero tampoco hay límite de intentos por IP
   antes de eso: cada conexión nueva puede volver a probar.
3. **Una versión no soportada cierra sin avisar.** Si `VER` no es `0x05` (hello/request) o `0x01`
   (auth), el parser lo detecta pero el servidor corta la conexión sin mandar ninguna respuesta
   (no hay, en ese caso, un código `REP` o `STATUS` que mandar: el formato del mensaje de error
   depende de la versión que el cliente dice hablar, que es justo la que no se entiende).
4. **`DOMAINNAME` tope 255 bytes**, por el campo de 1 byte de largo que define RFC 1928; no es
   un problema en la práctica (un FQDN válido no llega a esa longitud).

### Parte B

> _Borrador de C a partir del código; Salva, agregá/corregí lo que te parezca (sobre todo el
> máximo de conexiones medido abajo: hoy no hay ningún número todavía)._

1. **Pruebas de stress con un arnés propio en Python, no con una herramienta de carga
   dedicada** (`wrk`, `siege`). El cliente abre `N` conexiones SOCKS5 con un thread de Python
   por conexión: a partir de unas ~400-500 conexiones simultáneas el propio arnés (el GIL, un
   thread y un fd de sistema por conexión cliente) pasa a ser parte del cuello de botella, no
   solo el servidor. Ver `test/stress_test.py` y los resultados en el punto 7 de esta parte.
2. **Las direcciones de un FQDN se prueban de una en una, en el orden que da `getaddrinfo`**
   (requerimiento 4): no hay preferencia por IPv6 ni se intentan en paralelo (sin "Happy
   Eyeballs"), así que si la primera dirección tarda en fallar, se nota.
3. **Un `connect()` con una IP literal no pasa por el thread de resolución**: usa `getaddrinfo`
   con `AI_NUMERICHOST` en el mismo thread del selector. Es sincrónico, pero solo formatea la
   dirección (no resuelve nada por red), así que no bloquea de verdad.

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

> _Borrador de C a partir del código; Manu, agregá/corregí lo que te parezca._

1. **Sin argumentos con espacios.** El protocolo tokeniza por un único espacio y no soporta
   comillas ni escape (`docs/mgmt-rfc.txt` §3, decisión del grupo): un usuario o contraseña con
   un espacio adentro (que `users.c`, Parte C, sí permite si se dio de alta con `-u`) no se puede
   pasar por `USERS ADD`/`PASSWD` desde `mgmt-client`.
2. **Una línea de comando tiene un tope de 256 bytes en total** (`MGMT_LINE_MAX`), no por campo:
   un `USERS ADD <usuario> <contraseña>` con los dos campos cerca del máximo individual de 255
   bytes (`USERS_CRED_MAX`, Parte C) no entra en una sola línea y se rechaza con
   `ERR INVALID_ARGS línea demasiado larga`, aunque cada campo por separado sería válido.
3. **Sin contrapresión en la escritura** (ver el punto 11 de la Parte C arriba): un cliente que
   no lee sus respuestas puede hacer que se trunque la salida de su propia conexión.
4. **`mgmt-client` no reintenta la conexión** ni tiene modo interactivo: cada invocación hace un
   subcomando y cierra.

---

## 5. Posibles extensiones

### Parte A

> _Borrador de C; Beltrán, agregá/corregí lo que te parezca._

- **Soportar `GSSAPI` (RFC 1961)** u otros métodos de autenticación además de usuario/contraseña.
- **Responder con un código de error en vez de cerrar en silencio** ante una versión no
  soportada, si se define un formato de error "genérico" independiente de la versión.
- **Límite de intentos de autenticación por IP**, para que la Parte C no tenga que absorber en
  el access log un volumen ilimitado de `event=auth_fail` (ver punto 4 de la Parte C).

### Parte B

> _Borrador de C; Salva, agregá/corregí lo que te parezca._

- **Resolver y probar direcciones en paralelo** ("Happy Eyeballs", RFC 8305) en vez de agotar
  una por una.
- **`BIND` y `UDP ASSOCIATE`** (hoy responden `REP 0x07`, no soportados): quedan fuera del
  alcance de este TP pero son la extensión más directa del protocolo.
- **Timeout propio para la resolución de nombres** (`REQUEST_RESOLV`), hoy acotado solo por el
  resolver de libc (ver punto 10 de las limitaciones de la Parte C).

### Parte C

- **Thread de log.** Un thread que solo escriba el log desde una cola permitiría afirmar que el
  selector nunca se bloquea por el disco. Cambia solo `accesslog.c` (decisión D1).
- **Rotación de logs** reabriendo el archivo por una señal o un comando de management.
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

> _Borrador de C; Manu, agregá/corregí lo que te parezca._

- **Cifrado del canal** (TLS), para no mandar las credenciales del administrador en texto
  plano (ver la sección de seguridad de `docs/mgmt-rfc.txt`).
- **Comillas o escape para argumentos con espacios** en `USERS ADD`/`PASSWD` (ver limitación 1
  arriba), si se necesitan usuarios con espacios desde `mgmt-client`.
- **Modo interactivo o un REPL** en `mgmt-client`, para no reconectar y re-autenticar en cada
  comando.
- **Suscripción a eventos** (por ejemplo, notificar sin que el cliente tenga que hacer polling
  cuando cambia una métrica o se rechaza una autenticación).

---

## 6. Conclusiones

_PENDIENTE (Parte C; se escribe al final, cuando todas las demás secciones estén completas)._

---

## 7. Ejemplos de prueba

### Parte A

> _Borrador de C a partir de los tests existentes; Beltrán, agregá el detalle de cómo probaste
> mensajes partidos de a 1 byte con un cliente real (`AGENTS.md` §9), si lo hiciste aparte de
> los unitarios._

`test/hello_test.c` (6 casos), `test/auth_test.c` (8) y `test/request_test.c` (12) prueban cada
parser con Check: mensaje válido alimentado de a 1 byte, `NMETHODS`/`ULEN`/`PLEN` en los bordes
(0, máximo), versión no soportada, `ATYP` no soportado, `FQDN` vacío o en el largo máximo (255),
bytes de más que quedan para el siguiente mensaje, y el `marshall` de cada respuesta. Corren con
`make test`.

### Parte B

> _Borrador de C; Salva, agregá/completá los casos de conexión si falta algo. Las pruebas de
> stress (abajo) las corrió C, a pedido del equipo._

Casos de conexión a probar manualmente (`AGENTS.md` §9), con el servidor corriendo:

```sh
curl -v --socks5-hostname user:pass@127.0.0.1:1080 http://example.com/            # FQDN → IPv4/IPv6
curl -v --socks5 user:pass@127.0.0.1:1080 http://[::1]:8000/                     # IPv6
curl -v --socks5-hostname user:pass@127.0.0.1:1080 http://localhost:9/           # nadie escucha: REP 0x05
```

Y, con un `/etc/hosts` que mapee un nombre a una IP muerta y otra viva (o un dominio con AAAA
inalcanzable), confirmar que el servidor prueba la siguiente dirección (requerimiento 4) en vez
de fallar con la primera.

**Pruebas de stress.** `test/stress_test.py` (requiere el build de `make`, nunca `make debug`:
los sanitizers cambian memoria y fds — `AGENTS.md` §9). Levanta su propio `socks5d` y un
servidor de eco TCP local; para cada nivel de concurrencia `N` abre `N` conexiones SOCKS5
(`CONNECT` al eco) en paralelo —un thread de Python por conexión del lado del cliente—, hace eco
bidireccional continuo durante `STRESS_DURATION` segundos y mide cuántas lograron autenticarse y
conectar, el pico de `conexiones_concurrentes` muestreado por management durante el nivel, y el
throughput agregado y por conexión:

```sh
make clean && make                 # SIN sanitizers: obligatorio para medir (AGENTS.md §9)
python3 test/stress_test.py        # ~1-2 min; niveles/duración por STRESS_LEVELS y STRESS_DURATION
```

Corrida en Linux (WSL2 Ubuntu, 22 cores, `ulimit -n 65536`), niveles de 10 a 600 conexiones,
payload de eco de 32 KiB, 5 s por nivel (tabla completa, generada por el script, en
`test/stress_results.md`):

| N | ok | fail | pico concurrentes | MB/s agregado | KB/s por conexión | latencia conexión (ms, prom) |
|---|----|------|--------------------|----------------|--------------------|-------------------------------|
| 10 | 10 | 0 | 10 | 100.3 | 10274.8 | 12.6 |
| 50 | 50 | 0 | 50 | 95.2 | 1950.6 | 28.1 |
| 100 | 100 | 0 | 100 | 87.4 | 894.7 | 68.9 |
| 200 | 200 | 0 | 200 | 82.1 | 420.4 | 206.7 |
| 300 | 300 | 0 | 300 | 74.4 | 253.9 | 345.6 |
| 400 | 391 | 9 | 400 | 70.7 | 185.2 | 283.6 |
| 500 | 482 | 18 | 413 | 75.8 | 160.9 | 201.6 |
| 520 | 453 | 67 | 428 | 76.8 | 173.6 | 148.5 |
| 560 | 500 | 60 | 426 | 75.7 | 155.1 | 233.7 |
| 600 | 567 | 33 | 422 | 72.4 | 130.8 | 463.4 |

**Lectura de los resultados:**

- **Máximo de conexiones simultáneas sin fallas: ~300-400.** Hasta 300 conexiones el 100% logra
  autenticarse y conectar. A partir de 400 aparecen fallas (la conexión SOCKS se cierra al mandar
  el primer payload de eco: el servidor acepta el TCP pero no puede registrar el fd en el
  selector). Coincide con el tope documentado de `FD_SETSIZE` (1024 fds): 2 fds por conexión
  SOCKS + ~5 fds fijos (stdout/stderr, 2 sockets pasivos SOCKS —IPv4 e IPv6— y 1 de management)
  dan un tope teórico de (1024 − 5) / 2 ≈ 509 conexiones, justo donde empieza a degradar.
- **El servidor nunca se cae ni se cuelga al pasar ese tope.** `socksv5_passive_accept`
  (`src/socks5/socks5nio.c`) hace siempre `accept()`, y si `selector_register` falla porque el
  selector está lleno, cierra el socket aceptado en vez de romper algo — por eso las conexiones
  de más fallan limpio (la conexión se cierra enseguida) en lugar de colgar al cliente.
- **El throughput agregado sube con la concurrencia** (de ~100 MB/s con 10 conexiones a
  ~950 MB/s con 600, ver `test/stress_results.md`) porque hay más conexiones compartiendo la
  misma vuelta del selector, pero el **throughput por conexión cae fuerte**: de ~10 MB/s con 10
  conexiones a ~130 KB/s con 600. Esa caída por conexión, junto con la latencia de conexión
  (hello + auth + `CONNECT`) que crece de ~10 ms a varios cientos de ms cerca del límite, es la
  degradación que pide el enunciado (requerimiento 3).
- **El "pico de concurrentes" es una cota inferior, no el número exacto.** Se muestrea por
  management cada 200 ms desde el mismo proceso Python que corre los `N` threads cliente, así que
  compite por el GIL con ellos y puede perderse el instante exacto del máximo (por eso en la
  tabla queda por debajo de `ok` a partir de 400). La cuenta de éxitos/fallas por nivel sí es
  exacta: viene del resultado de cada conexión, no de una muestra.
- **El arnés de prueba es parte del cuello de botella** más allá de ~400-500 conexiones: un
  thread de Python por conexión cliente compite por el GIL y por el límite de fds del propio
  proceso de test, además del servidor bajo prueba. Los valores absolutos de throughput dependen
  de esto (y de que el eco y el proxy corren en la misma máquina, sobre loopback, en WSL2); el
  dato que importa es la curva de degradación relativa, no el MB/s absoluto.

Compilado sin ASan (`socks5d` de `make`, nunca `make debug`), como exige `AGENTS.md` §9 para
estas mediciones. El apagado con `SIGINT` al final de cada corrida (apagado ordenado agregado en
el PR #16 de fixes) cerró limpio en los 10 niveles, sin necesitar `SIGKILL`.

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

> _Borrador de C (la sesión de ejemplo es la de `docs/mgmt-rfc.txt` §8, que ya escribieron
> entre todos). Manu, agregá tests o ejemplos propios del parser/`mgmt-client` si tenés._

Sesión de ejemplo a mano, con `nc 127.0.0.1 8080` (o cualquier cliente de texto):

```
S: MGMT 1.0
C: AUTH admin secreto123
S: OK
C: METRICS
S: OK
S: conexiones_historicas=42
S: conexiones_concurrentes=3
...
S: .
C: USERS ADD pepe 1234
S: OK
C: QUIT
S: OK
```

Con `mgmt-client` (equivalente, sin tener que escribir el protocolo a mano):

```sh
./mgmt-client -u admin -p secreto123 metrics
./mgmt-client -u admin -p secreto123 users add pepe 1234
```

`test/mgmt_parse_test.c` prueba el parser de línea y el tokenizador alimentados de a 1 byte y
con líneas inválidas (vacía, más larga que `MGMT_LINE_MAX`, más argumentos que `MGMT_MAX_ARGS`).
`test/mgmt_smoke.sh` (compartido con la Parte C, ver sección 7 arriba) ejercita el protocolo
completo contra un `socks5d` real.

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

> _Borrador de C; Manu, agregá lo que te parezca (la sesión de ejemplo del protocolo ya está
> en la sección 7)._

Además de lo que ya administra la Parte C (usuarios, timeouts), por management también se
activa o desactiva el sniffer POP3 y se cambia el nivel del log de depuración:

```sh
./mgmt-client -u admin -p admin config get sniffer
./mgmt-client -u admin -p admin config set sniffer off      # requerimiento 9: toggle en runtime
./mgmt-client -u admin -p admin config set log_level DEBUG  # más detalle en stderr
```

Un `CONFIG SET` con una clave inexistente o un valor fuera de rango no cambia nada y lo dice:

```sh
$ ./mgmt-client -u admin -p admin config set idle_timeout -5
error del servidor: INVALID_ARGS valor invalido para esa clave
```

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

> _Borrador de C a partir del código; Beltrán y Salva, agreguen/corrijan lo que les parezca
> (sobre todo las decisiones que tomaron que no se ven leyendo el código solo)._

**Máquina de estados.** Cada conexión SOCKS es un `struct socks5` (ver 11.4) más una
`state_machine` (`src/lib/stm.c`, de la cátedra) atada a una tabla fija de estados
(`client_statbl` en `socks5nio.c`):

```
HELLO_READ → HELLO_WRITE → AUTH_READ → AUTH_WRITE → REQUEST_READ
   → [REQUEST_RESOLV (si el ATYP es FQDN) →] REQUEST_CONNECTING → REQUEST_WRITE
   → COPY → SOCKS_DONE
cualquiera → SOCKS_ERROR
```

Cada estado define solo los callbacks que necesita: `on_arrival` (inicializa su parser e
intereses), `on_read_ready`/`on_write_ready` (I/O parcial: lee o escribe lo que haya y vuelve al
selector, nunca hace un loop hasta completar el mensaje) y `on_departure` (libera lo propio,
por ejemplo `auth_read_close` borra la contraseña de memoria). Los tres callbacks de los
handlers del fd (`socksv5_read`/`write`/`block`) delegan en `stm_handler_read`/`write`/`block`,
que llaman al callback del estado actual y devuelven el próximo estado; si ese estado es
`SOCKS_DONE` o `SOCKS_ERROR`, `socksv5_done` desregistra los dos fds (cliente y origen) del
selector.

**`struct socks5` y su pool.** Una única alocación por conexión, de un pool de reuso de hasta
500 (requerimiento 1), con contador de referencias (`references`): la referencian el fd
cliente, el fd de origen (mientras existe) y, durante `REQUEST_RESOLV`, el thread de
resolución (para que la conexión no se libere si el cliente se cae mientras se resuelve el
nombre). `socks5_unref` solo libera o devuelve al pool cuando las referencias llegan a 0.

**Parsers incrementales.** `hello_parser`, `auth_parser` y `request_parser` son tablas de
estados chicas (un `enum` + un `feed(byte)`), sin buffering propio más allá de lo que necesitan
para armar un campo (usuario, contraseña, FQDN): el buffer de E/S es el mismo
`read_buffer`/`write_buffer` del `struct socks5`. `*_consume` los alimenta byte a byte desde ese
buffer hasta terminar el mensaje o vaciarlo, así que un mensaje partido en cualquier punto (un
`recv` que trae medio byte de `NMETHODS`, por ejemplo) se sigue procesando bien en la próxima
vuelta.

**Resolución y `connect` no bloqueante.** `REQUEST_RESOLV` delega en un thread aparte
(`resolv.c`, Parte B) que corre `getaddrinfo` y notifica al selector con
`selector_notify_block` al terminar; el thread no toca estado compartido salvo el resultado de
la resolución, como exige `AGENTS.md` §3. `REQUEST_CONNECTING` prueba una dirección por vez con
`connect()` no bloqueante; si falla, prueba la siguiente (requerimiento 4) hasta responder con
el `REP` que corresponde al último error.

**`COPY` y half-close.** Dos `struct copy` (uno por sentido) comparten los dos buffers del
`struct socks5`, cruzados: lo que lee del cliente es lo que se le escribe al origen, y
viceversa. El interés de cada fd (`OP_READ`/`OP_WRITE`) se recalcula en cada evento según haya
espacio para leer o datos pendientes para escribir. Un lado que manda EOF (`recv` devuelve 0)
le hace `shutdown(SHUT_WR)` al otro en cuanto termina de vaciarle lo que le quedaba pendiente
(half-close); la conexión se da por terminada cuando los dos sentidos quedan sin nada que leer
ni escribir.

### 11.3 Protocolo de management (Parte D)

> _Borrador de C a partir del código; Manu, agregá/corregí lo que te parezca (sobre todo por
> qué se eligió texto sobre binario y TCP sobre UDP, que fue una decisión del grupo)._

El servidor de management corre **en el mismo selector** que SOCKS: su propio `fd_handler`
(`mgmt_read`/`mgmt_write`/`mgmt_close`) se registra sobre el socket pasivo de management igual
que el de SOCKS sobre el suyo, así que un comando de management nunca compite con el tráfico
SOCKS por un thread aparte ni lo bloquea. Cada conexión es un `struct mgmt_conn` (sin pool de
reuso: son pocas y de vida corta) con un buffer de entrada incremental (`mgmt_line_buffer`,
línea a línea, byte a byte) y un buffer de salida de tamaño fijo, dimensionado para el peor
`USERS LIST` (decisión D9 de la Parte C) y escrito con `OP_WRITE`/E/S parcial como el resto del
servidor. `mgmt_dispatch` tokeniza la línea (`mgmt_parse_command`) y compara el primer token
contra cada comando conocido (`strcasecmp`): no hace falta una grámatica más general para un
protocolo de 6 comandos. Antes de `AUTH`, el único comando válido es el propio `AUTH`, y la
comparación de credenciales es en tiempo constante para no filtrar por tiempo cuál de los dos
campos (usuario o contraseña) fue el que falló.

`mgmt-client` (`src-client/`) es, a propósito, mucho más simple que el servidor: conecta de
forma bloqueante (no es un camino caliente, es una herramienta de línea de comandos que hace
una sola cosa por invocación), manda `AUTH` con lo que vino por `-u`/`-p`, traduce el
subcomando elegido a un único comando del protocolo y lee la respuesta (sabe de antemano, según
qué subcomando mandó, si tiene que esperar un listado multilínea o una sola línea).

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
