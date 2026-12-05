# Decisiones de diseño — Parte C

Registro de decisiones de la Parte C (estado del servidor, logs y sniffer), con el porqué,
para el informe y para la defensa. Una decisión por entrada. Si una se revisa, se agrega
una nota al final de esa entrada en vez de borrarla.

## Resumen de lo decidido

| # | Decisión | Elegido | Alternativas descartadas |
|---|----------|---------|--------------------------|
| D1 | E/S del access log | Archivo con buffer, un flush por vuelta del selector | Cola + fd no bloqueante; thread de log (queda como mejora pendiente) |
| D2 | Qué IP registra | `ip=` con la IP a la que realmente se conectó, además de `dest=` | Solo el destino pedido |
| D3 | Intentos de auth fallidos | Línea `event=auth_fail` en el mismo access log | Solo el contador; archivo aparte |
| D4 | Firma de `accesslog_write` | Recibe `const struct request *` (Parte A) y la IP destino | Primitivos (atyp, destino como texto, puerto) |
| D5 | Largos de usuario/contraseña en la auth | El parser de auth guarda `ulen`/`plen` y `users_check` los recibe | `strlen` en `socks5nio.c`; rechazar `0x00` en el parser |
| D6 | Quién traduce texto ↔ valores de `config` | `config.c` expone `config_get_str` / `config_set_str` con la tabla de claves | `mgmt.c` traduce con los setters tipados |
| D7 | Formato de `METRICS` | Claves en español: las 4 del RFC ampliadas; las arma `mgmt.c` desde el snapshot | Claves en inglés iguales a los campos; `metrics_format` en `metrics.c` |
| D8 | Credenciales del administrador de management | `-a user:pass`; sin él, `admin:admin` solo si management escucha en loopback | `-a` obligatorio; contraseña aleatoria al arrancar |
| D9 | `USERS` en management: tabla llena y `LIST` | `ERR USERS_FULL` nuevo; buffer de salida para el peor `LIST`, armado directo | `INTERNAL_ERROR` para tabla llena; listado por partes |
| D10 | Timeouts de `connect` e inactividad | Barrido de 1 vez por segundo sobre una lista de conexiones activas; `buffer_size` se saca de la config | Dejar las claves sin efecto; buffers configurables |
| D11 | Ruta del access log | `-A <archivo>`, default `access.log`; si no abre, el servidor no arranca | Variable de entorno; ruta fija; caer a stdout |
| D12 | Sniffer POP3 | Máquina de 3 estados, un sentido por vez, solo loguea con `+OK`, reusa el access log | Devolver la credencial al que llama; archivo aparte |
| — | Línea de cierre con bytes y duración | No se hace (no la pide el req. 8) | — |

---

## D1 — Cómo escribe el access log sin frenar al selector

**Fecha:** 2026-11-26 · **Estado:** decidida (revisable, ver "Mejora pendiente")

**Contexto.** La consigna hace condición de aprobación que la E/S sea no bloqueante
(`docs/20262-r0.txt`, sección 3), y `AGENTS.md` §8 pide que el log no bloquee el selector.
El access log (requerimiento 8) escribe una línea por request en el thread del selector.

**Opciones consideradas.**

| Opción | Qué hace | Problema |
|--------|----------|----------|
| A. Archivo + buffer | Buffer de stdio; un `write()` por vuelta del selector | El `write()` sigue siendo bloqueante en teoría |
| B. Cola + fd no bloqueante | Cola en memoria que vacía un fd `O_NONBLOCK` registrado con `OP_WRITE` | `O_NONBLOCK` no hace nada sobre archivos regulares y `select()` siempre los da por listos: solo sirve con pipes, sockets o terminal. Además hay que resolver la cola llena |
| C. Thread de log | Un thread escribe de una cola compartida (patrón de `selector_notify_block`) | Cola compartida con mutex, política de cola llena, cierre ordenado (`join`), más difícil de testear y de depurar con sanitizers |

**Decisión: A.** Las líneas se acumulan en un buffer de stdio de 16 KiB y `main` llama a
`accesslog_flush()` una vez por vuelta del selector. Por defecto se escribe en un archivo
(`access.log`), no en stdout.

**Por qué.**
- Escribir a un archivo regular casi nunca bloquea: el kernel lo guarda en memoria y lo
  baja a disco después. El riesgo real está en stdout si va a un pipe o una terminal, y por
  eso el default es un archivo.
- La opción B no aporta nada sobre un archivo regular, y perder líneas con la cola llena es
  peor que bloquear un instante en un log de auditoría.
- La opción C es la única que garantiza no bloquear, pero agrega sincronización entre
  threads en un servidor que hoy es de un solo thread.
- La API pública (`accesslog_write`) es idéntica en las tres opciones, así que cambiar de
  opción después no afecta a las Partes A, B ni D.

**Consecuencias / limitaciones (van al informe, sección "Limitaciones").**
- El `write()` a disco sigue siendo bloqueante: un disco o un NFS colgado frenaría al
  selector. Se absorbe en el page cache, pero no está garantizado.
- Si el proceso muere sin cerrar limpio (`kill -9`), se pierde lo que quedó en el buffer: a
  lo sumo una vuelta del selector (el selector despierta al menos cada 10 s por timeout).
  Con `SIGINT`/`SIGTERM` se vuelca todo en `accesslog_close`.
- Si el buffer se llena en medio de una vuelta, stdio hace un `write()` extra.

**Mejora pendiente (si sobra tiempo antes de la entrega).** Pasar a la opción C: un thread
que solo escribe el log, sin necesidad de avisarle nada al selector (más simple que el de
`getaddrinfo`). Cambia solo `src/server/accesslog.c`. Es la única forma de poder afirmar
"el selector nunca se bloquea por el log".

---

## D2 — El access log registra la IP a la que realmente se conectó

**Fecha:** 2026-11-26 · **Estado:** decidida

**Contexto.** El requerimiento 8 pide que el administrador pueda saber quién se conectó a
cierto sitio y cuándo ante una queja externa. Hasta ahora la línea solo tenía el destino
pedido por el cliente (por ejemplo `example.com`).

**Problema.** La queja la hace el dueño del sitio, que ve en su log la IP del proxy y la
hora, no el nombre que usó el cliente. Si trae la IP del servidor, un `grep` por IP no
encuentra nada. Además un nombre puede resolver a IPs distintas según el momento o el
balanceo, y después el administrador ya no puede reconstruirlo consultando el DNS.

**Decisión.** Cada línea lleva `ip=<IP>` además de `dest=<lo pedido>:<puerto>`:

```
2026-11-26T22:42:31Z user=alice client=10.0.0.5:51234 atyp=fqdn dest=example.com:80 ip=93.184.216.34 rep=0x00
```

- Si hubo que probar varias IPs (requerimiento 4), se loguea la que funcionó; si fallaron
  todas, la última que se intentó.
- Si no hubo ninguna (`getaddrinfo` sin resultados, request rechazado antes de conectar):
  `ip=-`.
- `accesslog_write` recibe un `struct sockaddr *dest_ip` (puede ser `NULL`), no un string:
  el formato (incluida la IPv6) lo resuelve el módulo y la Parte B no formatea nada. El
  puerto de esa estructura se ignora; el puerto ya está en `dest=`.

**Limitación (va al informe).** Una IP no identifica un sitio: con CDNs o hosting
compartido muchos sitios comparten IP. Por eso se guardan juntos el nombre, la IP y la hora.

**Quién lo completa.** La Parte B, que es quien conoce la IP a la que conectó. Ver el
comentario de `accesslog_write` en `src/server/accesslog.h`.

---

## D3 — Los intentos de autenticación fallidos quedan en el access log

**Fecha:** 2026-11-26 · **Estado:** decidida

**Contexto.** Hasta ahora un fallo de RFC 1929 solo sumaba `metrics_auth_fail`, un contador
global: sin quién lo intentó, desde dónde ni cuándo. El requerimiento 8 pide entender los
accesos de cada usuario.

**Opciones.** (A) dejar solo el contador; (B) una línea en el mismo access log; (C) un
archivo aparte (`auth.log`).

**Decisión: B.** Una línea por intento fallido, con un campo `event=` que distingue el tipo
de línea. Las líneas de requests pasan a llevar `event=request`:

```
2026-11-26T22:42:31Z event=request user=alice client=10.0.0.5:51234 atyp=fqdn dest=example.com:80 ip=93.184.216.34 rep=0x00
2026-11-26T22:42:45Z event=auth_fail user=admin client=203.0.113.5:40022
```

- `accesslog_auth_fail(client, user, ulen)` lo llama la Parte A al rechazar las credenciales
  (el mismo par `user, ulen` que le pasa a `users_check`). La contraseña no se recibe ni se
  loguea nunca.
- Un `grep user=bob` muestra todo lo que ese usuario hizo o intentó: éxitos y fallos juntos.
  `grep event=auth_fail` lista solo los rechazos.
- `metrics_auth_fail` se sigue contando.
- C descartada: dos archivos que rotar y buscar, sin ganar nada sobre B.

**Limitaciones (van al informe).**
1. **Un anónimo controla el volumen del log.** Hasta ahora cada línea requería haberse
   autenticado; con D3 cualquiera que llegue al puerto genera líneas. No hay límite de tasa
   (sería excesivo para este TP). El tamaño de cada línea sí está acotado: el usuario se
   trunca a 255 bytes.
2. **`user=` puede contener una contraseña**, si alguien la escribió en el campo de usuario.
   Se trunca y se limpia, pero ese dato queda en el archivo.

---

## D4 — `accesslog_write` recibe el `struct request`

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** El contrato original recibía primitivos (usuario, cliente, tipo de dirección,
destino como texto, puerto) para que el access log no dependiera de `request.h`. Al integrar,
la Parte A ya tenía el `struct request` parseado en cada conexión y llamaba a
`accesslog_write(user, client, &request, reply)`.

**Opciones.** (A) primitivos: el que llama convierte la dirección a texto y arma el puerto;
(B) recibir `const struct request *`: el log arma el texto él mismo.

**Decisión: B.**

```c
void accesslog_write(const char *user, const struct sockaddr *client,
                     const struct request *req, const struct sockaddr *dest_ip,
                     enum socks_reply rep);
```

- El log saca de `req` el tipo de dirección, el destino (FQDN, IPv4 o IPv6 con `inet_ntop`) y el
  puerto. `dest_port` está en network byte order (como lo deja el parser): el log hace `ntohs`.
  Antes el que llamaba tenía que acordarse de convertirlo y era fácil equivocarse.
- Evita que A y B repitan el código de "dirección a texto" en cada punto donde se llama.
- Costo: el log depende de `request.h` (Parte A). Es aceptable: es un header de tipos y el
  módulo ya conoce los códigos `REP` de RFC 1928.
- Se pasa `enum socks_reply` en lugar de `uint8_t`, para que el compilador marque un `REP` inventado.
- ATYP desconocido (request rechazado con `REP 0x08` antes de leer el destino): se registra
  `atyp=unknown dest=-:0`. Usuario vacío (todavía no hubo auth): `user=-`.
- La IP destino sigue saliendo de `s->origin_addr` (la última a la que intentó conectar B;
  `NULL` si no hubo ninguna), tal como en D2.

---

## D5 — La auth usa los largos reales (ULEN/PLEN), no `strlen`

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** RFC 1929 manda `ULEN` + bytes y permite un `0x00` dentro del campo. El parser de
auth de la Parte A guardaba usuario y contraseña con `'\0'` final pero sin los largos, y
`socks5nio.c` los recuperaba con `strlen`. Con eso `alice\0xyz` se veía como `alice` y
`pass\0lo-que-sea` como `pass`: varias contraseñas válidas para el mismo usuario, y el access
log mostraba un usuario distinto del que llegó. No es un bypass (hay que acertar el prefijo
real), pero es una ambigüedad innecesaria.

**Opciones.** (A) dejar `strlen`; (B) el parser guarda `ulen`/`plen`; (C) rechazar `0x00` en el
parser; (D) volver a `users_check(user, pass)` con strings.

**Decisión: B.** `struct auth_parser` suma `uint8_t ulen, plen` (se setean al cerrar cada
campo; 255 entra en un `uint8_t`) y `socks5nio.c` llama
`users_check(username, ulen, password, plen)`. Es el cambio más chico que lo arregla y no cambia
qué acepta el servidor: C rechazaría tráfico válido según el RFC.

- `users_check` compara con longitud explícita, así que un `0x00` embebido nunca coincide con un
  prefijo. Tests: `test_check_with_embedded_nul` (users) y `test_lengths_with_embedded_nul`
  (auth).
- Un usuario autenticado siempre coincide exacto con uno de la tabla (que no tiene `0x00`), por
  lo que `s->username` y el access log quedan consistentes.
- `accesslog_auth_fail` recibe `ulen` real: los bytes `0x00` del intento fallido se loguean como `_`.
- Toca archivos de la Parte A (`auth.h`, `auth.c`, `socks5nio.c`): hay que avisarle.

---

## D6 — `config` expone una API de texto para management

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** Los stubs de la Parte D hablaban en texto (`CONFIG GET log_level` → `INFO`),
mientras que `config.h` tenía setters tipados con rango. Había que decidir quién traduce.

**Opciones.** (A) `config.c` expone `config_get_str(key, out, n)` / `config_set_str(key, value)`
con la tabla de claves; (B) `mgmt.c` mapea claves y parsea valores con los setters tipados.

**Decisión: A.**

```c
typedef enum { CONFIG_STR_OK, CONFIG_STR_NOT_FOUND, CONFIG_STR_INVALID } config_status;
config_status config_get_str(const char *key, char *out, size_t outlen);
config_status config_set_str(const char *key, const char *value);
```

| Clave | Valor | Rango |
|-------|-------|-------|
| `connect_timeout` | segundos | 1 – 300 |
| `idle_timeout` | segundos | 0 – 86 400 (0 = sin timeout) |
| `sniffer` | `on` / `off` | — |
| `log_level` | `DEBUG` / `INFO` / `ERROR` / `FATAL` | — |

> Nota (D10): la clave `buffer_size` (512 – 1 048 576 bytes) estaba en esta tabla pero no
> cambiaba nada: los buffers son arreglos fijos de 4096 bytes dentro de `struct socks5`. Se quitó
> para no exponer una clave que no hace nada. Ver D10.

- Los rangos y el formato se validan en un solo lugar, junto al estado. `mgmt.c` solo mapea
  el resultado: `NOT_FOUND` → `ERR NOT_FOUND`, `INVALID` → `ERR INVALID_ARGS`.
- Los enteros son solo dígitos decimales: `-1`, `+4096`, ` 4096`, `4096x` y los desbordes se
  rechazan (`strtoul` aceptaría los primeros). `sniffer` y `log_level` no distinguen
  mayúsculas; las claves sí (van en minúsculas). Un valor inválido no cambia nada.
- Costo asumido: `config.c` conoce los nombres de las claves y el formato de texto. Es una
  tabla de cinco entradas y está en un solo archivo; si el formato del protocolo cambiara se
  reescribe ahí.
- Toca `src/mgmt/mgmt.c` (Parte D): se borró el stub de config y `CONFIG GET/SET` llaman a
  esta API. Los nombres `log_level` y `sniffer` que ya usaba D no cambian.

---

## D7 — Formato de `METRICS` en el protocolo de management

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** El stub de la Parte D devolvía 4 claves en español y el RFC prometía además un
conteo por `REP`. `metrics.h` entrega un snapshot con más datos (pico, bytes por sentido,
auth ok, `REP` 0x00–0x08). `mgmt-client` no parsea las claves, así que el formato era libre.

**Opciones.** (A) claves en inglés iguales a los campos del snapshot; (B) claves en español,
las del RFC ampliadas.

**Decisión: B**, y el texto lo arma `mgmt.c` (`mgmt_format_metrics`) a partir de
`metrics_get()`. Una línea `clave=valor` por métrica, siempre en este orden:

```
conexiones_historicas  conexiones_concurrentes  conexiones_pico
bytes_cliente_a_origen bytes_origen_a_cliente   bytes_totales (suma de los dos)
auth_ok                fallos_auth
rep_0x00 … rep_0x08
```

- Las 4 claves del RFC se mantienen; el resto se agrega. El idioma coincide con el de los
  mensajes `ERR` del protocolo.
- ¿Por qué lo formatea `mgmt.c` y no `metrics.c`, si en D6 fue al revés? En `config` había
  validación de rangos que conviene tener junto al estado. `metrics` solo entrega números
  sin reglas: armar el texto es presentación del protocolo y le toca a D.
- Las métricas son **solo del proxy SOCKS**: se sacó de `mgmt.c` el conteo de sus propias
  conexiones y bytes (sumaba al mismo contador que SOCKS). Un `AUTH` fallido del administrador
  ya no suma a `fallos_auth` (que es RFC 1929); queda como línea `INFO` en el log de debug.
- El buffer de la respuesta pasó de 512 a 1024 bytes (17 líneas ≈ 400 bytes). Si algún día no
  alcanza, el texto se corta en una línea completa, nunca a la mitad.
- Toca archivos de la Parte D: `mgmt.c`, `mgmt.h` (declara `mgmt_format_metrics`) y
  `docs/mgmt-rfc.txt` (sección 6 y ejemplo de sesión). Test: `test/mgmt_metrics_test.c`.

---

## D8 — Credenciales del administrador de management

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** El RFC de management pide autenticar al administrador con credenciales
configuradas por línea de comandos, y deja la opción a la Parte C. El enunciado no fija
credenciales y dice que los parámetros exactos se publican en otro documento.

**Opciones.** (A) `-a` obligatorio; (B) `-a` opcional con default `admin:admin` solo si
management escucha en loopback; (C) contraseña aleatoria impresa al arrancar.

**Decisión: B.**

- `-a <name>:<pass>` define el administrador.
- Sin `-a`: si `-L` es una IP de loopback (`127.0.0.0/8` o `::1`) se usa `admin:admin` y el
  servidor avisa por stderr al arrancar. Si `-L` es cualquier otra dirección, **el servidor se
  niega a arrancar** pidiendo `-a`. Así nunca queda una credencial conocida alcanzable desde la
  red. El valor por defecto de `-L` es `127.0.0.1`, por lo que probar en local no pide nada.
- Validación en `args.c` (`mgmt.h` define `MGMT_ADMIN_CRED_MAX = 100`): ambos campos de 1 a 100
  bytes y **sin espacios**. El protocolo manda `AUTH <user> <pass>` separado por espacios en una
  línea de 256 bytes, así que un espacio dentro de un campo o un campo largo nunca podrían
  autenticar. Antes `mgmt_init` truncaba a 63 bytes sin avisar.
- La comparación del `AUTH` es en tiempo constante (igual criterio que `users_check`) y evalúa
  usuario y contraseña siempre, para no filtrar cuál de los dos falló por tiempo.
- `mgmt_init` quedó declarada en `mgmt.h` y `main.c` la llama antes de aceptar conexiones.

**Limitaciones (van al informe).**
1. `-a user:pass` queda visible en `argv` (`ps`), igual que `-u`.
2. Las credenciales viajan en texto plano por el canal de management (ver sección de
   seguridad del RFC): se asume una interfaz de confianza, y la regla de loopback lo refuerza.
3. `::ffff:127.0.0.1` (IPv4 mapeada) no se considera loopback: se pide `-a`. Es lo conservador.
4. Si la cátedra publica otro nombre de opción para las credenciales, hay que adaptar `args.c`.

---

## D9 — Management usa la tabla de usuarios real: `USERS_FULL` y `USERS LIST`

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** Al reemplazar el stub de usuarios de `mgmt.c` por `users.h` había que decidir qué
responder cuando la tabla está llena y cómo listar hasta 64 usuarios sin truncar (el buffer de
salida era de 2048 bytes y el intermedio de 512).

**Decisión.**
1. **`ERR USERS_FULL`** (código nuevo en el RFC, sección 7) cuando `users_add` devuelve
   `USERS_ERR_FULL`. Se prefirió a `INTERNAL_ERROR`, que sugiere una falla del servidor cuando en
   realidad se alcanzó un límite. El resto del mapeo: `EXISTS` → `USER_EXISTS`, `NOT_FOUND` →
   `NOT_FOUND`, `INVALID` → `INVALID_ARGS`.
2. **Buffer de salida dimensionado para el peor `LIST`** (opción A, no listado por partes):
   `MGMT_WBUF_SIZE = USERS_MAX × (USERS_CRED_MAX + 2) + 1024` ≈ 17 KB por conexión de management
   (son pocas). `USERS LIST` escribe línea por línea con `users_name_at(i)` directo al buffer,
   sin copia intermedia.

**Dos cuidados en `USERS LIST` para que el listado no se confunda con el protocolo:**
- Un nombre que empieza con `.` se envía con otro `.` adelante (como el *dot-stuffing* de POP3),
  porque un usuario llamado `.` (posible con `-u .:pw`) sería idéntico al terminador. El RFC lo
  documenta y `mgmt-client` quita el `.` de escape.
- Los caracteres de control en un nombre (posibles con `-u`) se reemplazan por `_`.

**Limitación (va al informe).** Un cliente que manda muchos comandos seguidos sin leer las
respuestas puede llenar el buffer de salida; hoy eso se trunca con un log de error en vez de
frenar al cliente (no hay contrapresión). El listado por partes lo resolvería y quedó como mejora.

**Prueba de punta a punta.** `test/mgmt_smoke.sh` levanta `socks5d` y verifica por TCP y con
`mgmt-client`: `AUTH`, `USERS`, `CONFIG`, `METRICS`, que el proxy use los usuarios dados de alta
por management, `USERS_FULL` al pasar de 64 y el escape del punto. Anduvo también con ASan
(`SOCKS5D=./socks5d-debug MGMT_CLIENT=./mgmt-client-debug bash test/mgmt_smoke.sh`), sin
reportes ni leaks al cerrar con SIGINT.

---

## D10 — Timeouts de `connect` y de inactividad

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** Tres de las cinco claves de `config` no hacían nada: `connect_timeout`,
`idle_timeout` y `buffer_size`. `connecting.c` definía `CONNECT_TIMEOUT_SEC 30` con un `TODO` y
no lo usaba, así que un `connect()` a una IP que no responde quedaba colgado hasta que el kernel
se rendía (minutos). Como cada conexión usa 2 de los ~1024 fds de `select()`, unos pocos
destinos colgados agotan el servidor. Además el requerimiento 7 pide cambiar configuración en
runtime y hoy solo `log_level` lo hacía de verdad.

**Opciones.** (A) timeouts reales con un barrido periódico; (B) A + buffers configurables;
(C) sacar las claves sin efecto.

**Decisión: A** (y `buffer_size` se sacó de la config).

**Cómo funciona**
- `struct socks5` entra en una **lista doble de conexiones activas** al crearse y sale al
  liberarse. Guarda `last_activity` (cada evento de I/O del selector la actualiza) y
  `connect_started`. Reloj monotónico (`clock_gettime(CLOCK_MONOTONIC)`), que no salta si
  cambian la hora del sistema.
- `main` llama a `socksv5_check_timeouts()` después de cada `selector_select`; hace trabajo a
  lo sumo una vez por segundo (el `select_timeout` del selector pasó de 10 s a 1 s para que
  despierte aunque no haya tráfico). Recorrer ≤ 500 conexiones una vez por segundo es barato.
- **`connect_timeout`** (por defecto 10 s): si un `connect()` en curso lo supera se trata como
  un fallo `ETIMEDOUT` del mismo modo que un error asíncrono: se cierra ese socket y se **prueba
  la siguiente dirección** (requerimiento 4); si no quedan, se responde **`REP 0x06`**. El
  tiempo corre **por cada dirección**, no en total. Para hacer la transición fuera de un evento
  de I/O se agregó `stm_force_state()` a `stm.c` (envuelve el `jump` interno; marcado `EXT`).
- **`idle_timeout`** (por defecto 300 s, 0 = nunca): se cierra la conexión sin I/O en ese
  tiempo, en cualquier estado salvo `REQUEST_RESOLV` y `REQUEST_CONNECTING`. Incluye el
  handshake, así que un cliente que se conecta y no dice nada también se corta (protege contra
  conexiones abiertas que no hacen nada, que gastan fds).
- Los dos valores se leen de `config_get()` **en cada barrido**: un cambio por management se
  aplica de inmediato, también a las conexiones y `connect()` que ya estaban en curso.

**`buffer_size` fuera de la config.** Hacerlo real exige buffers de tamaño variable por conexión
(hoy son dos arreglos fijos de `SOCKS5_BUFFER_SIZE` = 4096 dentro de `struct socks5`) y un pool de
reuso que contemple tamaños distintos. Se dejó como **mejora futura** (va al informe, junto con la
memoria por conexión). Mientras no haga nada, no se ofrece.

**Limitaciones (van al informe)**
1. La resolución de nombres (`REQUEST_RESOLV`) no tiene timeout propio: la acota el resolver de
   libc. Cortarla sin esperar al thread exigiría cancelarlo.
2. Las conexiones de **management** no tienen timeout de inactividad.
3. Granularidad de 1 segundo: un timeout de `N` s corta entre `N` y `N + 1` s.
4. Un `idle_timeout` de 300 s por defecto corta sesiones largas y quietas (por ejemplo un SSH
   inactivo); se sube con `CONFIG SET idle_timeout`, o 0 para desactivarlo.

**Pruebas.** `test/timeouts_smoke.py` (también `make smoke`) levanta `socks5d` y mide: corte de un
cliente mudo (~2 s), corte en `COPY` ~3 s después del último byte y no antes si hay tráfico,
`idle_timeout 0`, `REP 0x06` con un destino que no responde, bajar `connect_timeout` en caliente
alcanza a un `connect()` en curso, y que no queden conexiones contadas como abiertas. Anda con
ASan. Si el sistema no puede dejar un `connect()` colgado, ese escenario se saltea (`SKIP`).

---

## D11 — Opción `-A <archivo>` para la ruta del access log

**Decisión.** `socks5d -A <archivo>` elige dónde se escribe el access log. Sin la opción se usa
`access.log` en el directorio actual (`ACCESSLOG_DEFAULT_PATH`). El archivo se abre al arrancar
(en modo agregar); si no se puede abrir, el servidor **se niega a arrancar** y muestra el
motivo (`strerror`). `-A ""` se rechaza como argumento inválido. No hay modo "a stdout".

**Por qué.**
- El requerimiento 8 pide que un admin pueda responder "¿quién se conectó a X y cuándo?": hace
  falta poder ubicar el log donde el admin lo espera (`/var/log/...`), no solo en el cwd.
- Arrancar sin access log en silencio dejaría al servidor funcionando sin auditoría; es
  preferible fallar al inicio, cuando el admin está mirando.
- Sin modo stdout: stdout/stderr ya llevan el log de depuración (`logger.h`) y mezclarlos
  rompería el `grep` pensado para el access log.

**Alternativas descartadas.** Variable de entorno (no es convención POSIX del TP, getopt es lo
pedido); seguir con ruta fija (no se puede cambiar sin recompilar); caer a stdout si falla la
apertura (oculta el problema).

**Letra chica.** `-A` cambia la ruta solo al arrancar; reabrir el archivo en runtime
(rotación de logs) queda como mejora posible. La letra `-A` es nueva: agregada a la tabla de
opciones de `AGENTS.md` §7 si el equipo lo aprueba.

---

## D12 — Sniffer de credenciales POP3 (requerimiento 9)

**Fecha:** 2026-12-05 · **Estado:** decidida

**Contexto.** `pop3_sniffer.{h,c}` era un stub con la API definitiva: `pop3_sniffer_feed` no
hacía nada. El requerimiento 9 pide un disector tipo ettercap para POP3 que, de forma
incremental y sin alterar el flujo, capture `USER`/`PASS` confirmados por un `+OK` del
servidor, respetando `-N` y el toggle en runtime.

**Problema.** El header solo tenía un campo `line` para ir armando la línea que se está
leyendo: alcanza para reconocer `USER <nombre>`, pero no para retener la contraseña
mientras se espera la confirmación del servidor, porque para entonces `line` ya se está
reusando para la línea de respuesta (`+OK`/`-ERR`).

**Decisión.**
1. **Máquina de 3 estados** (`POP3_WAIT_USER` → `POP3_WAIT_PASS` → `POP3_WAIT_CONFIRM` →
   vuelve a `POP3_WAIT_USER`), guardada en el `int state` que ya tenía el header.
2. **Un campo nuevo, `pop3_pass[64]`**, para retener la contraseña capturada hasta que el
   `+OK` la confirma. Es el único cambio a la API del stub (el resto, `feed`/`init`/
   `applies`, queda igual); se documenta en el header porque decía "sin cambiar la API".
3. **Un solo sentido por vez**: `feed` ignora los bytes del sentido que no espera en cada
   estado (cliente→servidor mientras busca `USER`/`PASS`; servidor→cliente mientras espera
   la confirmación). Alcanza para el flujo típico de POP3 (un comando, una respuesta, de a
   uno) y es más simple que llevar dos líneas en construcción en paralelo.
4. **Solo se loguea con `+OK`**: un `-ERR` descarta la contraseña capturada sin registrarla
   y el sniffer vuelve a esperar un `USER`, para capturar un reintento con la contraseña
   correcta.
5. **Línea más larga que el buffer fijo de 96 bytes**: se descarta sin interpretarla (no
   se cae ni se la confunde con un comando válido), usando `(size_t) -1` como centinela en
   vez de agregar otro campo a la struct.
6. **El log reusa el access log** (no un archivo aparte): una línea nueva
   `event=pop3_capture user=<proxy> dest=<host>:<puerto> pop3_user=<u> pop3_pass=<p>`, con
   una función nueva `accesslog_pop3_capture` en `accesslog.c` (mismo criterio que D1/D3:
   sanitizar, truncar a 255 bytes, no-op sin `accesslog_init`). A diferencia de
   `accesslog_auth_fail`, que nunca recibe la contraseña RFC 1929, acá la contraseña
   capturada **es** el objetivo del requerimiento 9, así que se loguea tal cual.

**Alternativas descartadas.** Devolver la credencial capturada al que llama en vez de
loguearla directo (más genérico, pero quien llama es `copy.c`/Parte B, que no tiene por qué
conocer el formato del access log); un archivo separado para las credenciales (ver D1/D3:
no se ganaba nada separándolo).

**Limitaciones (van al informe).**
1. **No soporta pipelining** (varios comandos sin esperar cada respuesta): se simplificó a
   un comando esperando una respuesta por vez, que es como hablan los clientes POP3 reales.
2. **Solo un intento "en vuelo" por conexión**: si el cliente manda `USER`/`PASS` de dos
   logins intercalados (no debería pasar en POP3) se mezclarían.
3. **Case-insensitive solo en el nombre del comando** (`USER`/`PASS`/`+OK`/`-ERR`, como
   permite RFC 1939); un único espacio entre el comando y el argumento (lo que mandan todos
   los clientes reales).
4. Queda pendiente **cablearlo en `COPY`** (dos llamadas a `pop3_sniffer_feed`, una por
   sentido, más `pop3_sniffer_applies`/`init` al entrar a `COPY`): es código de la Parte B
   (`src/socks5/copy.c`, `socks5nio.h`), no se tocó en esta decisión.

**Pruebas.** `test/pop3_sniffer_test.c` (10 casos): captura confirmada por `+OK` alimentada
byte a byte en los dos sentidos, `-ERR` no loguea, reintento después de un `-ERR`, comandos
ignorados antes del primer `USER`, un segundo `USER` sin `PASS` reemplaza al primero, un
nombre más largo que el buffer se descarta sin romper el siguiente intento, y
`pop3_sniffer_feed` no hace nada si no se pasó por `pop3_sniffer_init`. `test/accesslog_test.c`
suma 3 casos para `accesslog_pop3_capture` (formato, default/saneado, no-op sin init).

---

## Pendientes de decidir (Parte C)

Se van charlando de a una; al decidir cada una se pasa a una entrada propia arriba.

- **Línea de cierre con bytes y duración**: descartada por ahora (no la pide el
  requerimiento 8 y obliga a la Parte B a llevar contadores por conexión). Si se quiere
  consumo por usuario, es más limpio como métrica por usuario.
- **Consulta del access log desde management** (Parte D): solo informar la ruta del archivo
  o guardar las últimas N líneas en memoria y devolverlas por el protocolo.
- **Zona horaria del access log**: hoy UTC (`...Z`). Alternativa: hora local con offset.
- **Valores por defecto de `config`**: timeout de connect 10 s, timeout de inactividad 300 s.
- **Tope de usuarios en runtime**: hoy `USERS_MAX = 64` (la línea de comandos admite 10).
