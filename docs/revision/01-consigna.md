# Revisión de requisitos — TPE Protocolos 2026/2 (primera entrega)

Fecha de revisión: 2026-12-07  
Revisado por: Agente 1 (análisis estático + tests T1–T7)  
Repo evaluado: `tpe_protos/` (rama main, estado al momento de la entrega)

---

## Sección 1: Requerimientos Funcionales

Los RF numeran según `docs/20262-r0.txt` §1.

| Nº | Requisito (resumen) | Estado | Evidencia | Qué falta |
|----|---------------------|--------|-----------|-----------|
| RF1 | Atender ≥ 500 clientes concurrentes | **Cumple** | T1 exitoso; `selector_new(1024)` en `src/server/main.c:154`; selector usa `select()` con límite FD_SETSIZE=1024, cada conexión SOCKS usa 2 fds → 500 clientes ≈ 1000 fds dentro del límite; docente confirmó funcionamiento | Documentar el límite real en el informe (ausente; ver RF requisito informe) |
| RF2 | Autenticación usuario/contraseña (RFC 1929) | **Cumple** | T1 exitoso (curl con credenciales `hola:123`); `src/socks5/socks5nio.c:150-178` implementa auth_read/auth_write; `src/server/users.c` implementa `users_check`; `src/socks5/auth.c` existe y compila | — |
| RF3 | CONNECT TCP a IPv4, IPv6 y FQDN | **Cumple** | T1: IPv4 exitoso (`127.0.0.1`) y FQDN exitoso (`--socks5-hostname`); `src/socks5/request.c` y `src/socks5/resolv.c` existen; `src/socks5/connecting.c` maneja `AF_UNSPEC` | IPv6 de origen no fue probado explícitamente en T1 |
| RF4 | Robusto: FQDN con múltiples IPs, intentar la siguiente si falla | **Cumple** | `src/socks5/connecting.c:57-102`: loop sobre `origin_resolution_current`, llama `connecting_try_next` al fallar cada candidato | — |
| RF5 | Reportar fallos con toda la potencia del protocolo (REP codes) | **Parcial** | T2 FALLA: `ECONNREFUSED` devuelve REP `0x04` (host unreachable) en vez de `0x05` (connection refused). Bug en `src/socks5/connecting.c:57-125`: `last_err = EHOSTUNREACH` (línea 59) se reinicializa en cada llamada a `connecting_try_next`; el error capturado por `getsockopt` en `connecting_write_ready` (línea 110-113) no se propaga: se llama a `connecting_try_next` que resetea `last_err`. La función `errno_to_reply` (línea 16-25) está correctamente definida pero nunca recibe ECONNREFUSED | Preservar `err` de `getsockopt` y pasarlo a `connecting_try_next` / `socksv5_request_reply` directamente |
| RF6 | Métricas (conexiones históricas, concurrentes, bytes transferidos) | **No cumple** | T4 confirma que el management no conecta; `src/server/metrics.c:1-27`: TODAS las funciones son stubs vacíos (cuerpos en blanco o con `(void)` sobre los argumentos). Comentario en línea 3: "TODO Parte C: stub provisorio". Las métricas de `src/mgmt/mgmt.c:76-84` son variables locales a mgmt.c desconectadas de los contadores reales de SOCKS | Implementar `metrics.c` con contadores reales; conectar con `copy.c` (ya llama `metrics_bytes`) y `socks5nio.c` (ya llama `metrics_conn_open`/`metrics_conn_close` via stubs) |
| RF7 | Gestionar usuarios y configuración en runtime sin reiniciar | **Parcial** | `src/mgmt/mgmt.c` implementa `USERS ADD/DEL/PASSWD/LIST` y `CONFIG GET/SET`, y el server de management (`mgmt_passive_accept`) existe y es funcional. Sin embargo: (a) `src/mgmt/mgmt.c` y `src/mgmt/mgmt_parse.c` NO están en el `Makefile` (ninguna de las fuentes en `ALL_SRCS`); (b) `src/server/main.c:34-51` usa el stub `passive_accept` que llama `close(client)` inmediatamente, **no** `mgmt_passive_accept`; (c) T4 confirma falla: "banner inválido o conexión cerrada". Los usuarios del proxy se gestionan con stubs locales en `mgmt.c` desconectados de `users.c` | Agregar `src/mgmt/mgmt.c` y `src/mgmt/mgmt_parse.c` a `ALL_SRCS` en el Makefile; reemplazar `passive_accept` por `mgmt_passive_accept` en `main.c` (el TODO está marcado en línea 34); conectar stubs de mgmt con `users.h` real |
| RF8 | Access log (usuario, cliente, destino, timestamp) | **Parcial** | T6 confirma que el log produce líneas. Tres problemas: (1) **Timestamps fijos**: `src/utils/logger.h:30` usa `__DATE__` y `__TIME__` de precompilación → todos los timestamps son la hora de compilación (`04:16:31`), no la de ejecución; (2) **Sin destino**: `src/server/accesslog.c:9-11` llama `LOG(INFO, "access: user=%s client=%s atyp=%d rep=%d", ...)` — no imprime host ni puerto destino; comentario dice "stub provisorio"; (3) Log va a stderr, no a un archivo configurable | Usar `time(NULL)` + `strftime` para timestamp real; agregar campo destino (`req->dest` según `atyp`); opción de redirigir a archivo |
| RF9 | Sniffer POP3 de credenciales | **Excluido — primera entrega** | — | — |

---

## Sección 2: Requerimientos No Funcionales

Los RNF numeran según `docs/20262-r0.txt` §2.

| Nº | Requisito | Estado | Evidencia | Qué falta |
|----|-----------|--------|-----------|-----------|
| RNF1 | C11 (`-std=c11`) | **Cumple** | `Makefile:6`: `-std=c11 -Wall -Wextra -pedantic -g -D_POSIX_C_SOURCE=200112L -pthread`; T7: `make` con gcc sin warnings | — |
| RNF2 | I/O no bloqueante multiplexada (suscripciones al selector) | **Parcial** | **Correcto en SOCKS**: `connect` vía `EINPROGRESS` + `selector_register(OP_WRITE)` en `src/socks5/connecting.c:81-98`; `accept` vía `selector_register(OP_READ)` en `main.c:110`; `recv`/`send` siempre en callbacks del selector. **Problema T3**: transición `HELLO_WRITE → AUTH_READ` en `src/socks5/socks5nio.c:112-126` llama `selector_set_interest_key(key, OP_READ)` y retorna. Si los bytes de AUTH llegaron en el mismo segmento TCP que el HELLO (pipelining), el kernel buffer ya fue leído y `pselect` no vuelve a disparar `OP_READ` para ese fd → auth bytes pendientes en `read_buffer` no son procesados hasta que llega más tráfico. Mismo patrón en `copy.c:67-68`: post-lectura setea `OP_WRITE` en el otro fd y retorna, requiriendo un ciclo `pselect` adicional (mención del docente, no es un bug crítico pero es ineficiencia). **Management** (cuando esté conectado): `mgmt.c:233-255` usa `recv` bloqueante dentro de un callback del selector — correcto porque el socket es no bloqueante y verifica `n <= 0`; sin embargo el byte-a-byte en `mgmt_read` no está fuera del selector. | Agregar llamada a `auth_read` en `hello_write` si `buffer_can_read(d->rb)` antes de retornar, o diseñar un mecanismo de "callback inmediato" para el caso de pipelining |
| RNF3 | Performance, escalabilidad, pruebas de stress (informe requerido) | **No cumple** | `docs/informe.md` no existe (ni PDF equivalente). README.md:23 dice "Informe: pendiente". Las preguntas obligatorias de la consigna (máximo conexiones simultáneas, degradación del throughput) no están respondidas. El test `test/` solo tiene unit tests de parsers, no scripts de stress. Selector usa `select()` con FD_SETSIZE=1024; el límite es conocido pero no documentado con mediciones | Informe con sección de stress; al menos tabla de conexiones simultáneas vs throughput |
| RNF4 | POSIX Utility Conventions (getopt, argumentos) | **Cumple** | Servidor (`src/server/args.c:97`): `getopt(argc, argv, "hl:L:Np:P:u:v")` — implementa `-h`, `-v`, `-l`, `-L`, `-p`, `-P`, `-u`, `-N`. Cliente (`src-client/args.c:68`): `getopt(argc, argv, "hL:P:u:p:v")` — implementa `-h`, `-v`, `-L`, `-P`, `-u`, `-p`. Comportamiento POSIX correcto: opción desconocida → error + usage | — |
| RNF5 | Protocolo de management documentado + cliente implementado | **Parcial** | RFC escrito: `docs/mgmt-rfc.txt` y `docs/rfc-monitoreo.txt` existen (dos archivos con contenido similar; verificar cuál es el definitivo). Cliente `mgmt-client` compilado con subcomandos completos (`src-client/main.c`). **Sin embargo**: el servidor de management no está conectado a `socks5d` (ver RF7 arriba) → no es posible probar el cliente contra el servidor | Conectar el servidor de management (Makefile + main.c) para que el RFC sea verificable |
| RNF6 | Compilable con `make` | **Cumple** | T7: `make` con gcc éxito, sin warnings. `Makefile` tiene targets `all`, `debug`, `test`, `clean`. Si `src-client/` tiene fuentes, genera `mgmt-client` | — |
| RNF7 | Uniformidad de argumentos servidor/cliente | **Cumple con observación** | `-L <addr>` y `-P <port>` son consistentes entre servidor y cliente. Diferencia documentada: servidor usa `-u user:pass` (credencial del proxy); cliente usa `-u <usuario>` y `-p <password>` (credenciales del admin). Esta diferencia es intencional y razonable (contextos distintos), pero no está explicitamente justificada en la documentación. `README.md:79-98` documenta ambas tablas correctamente. `src/server/args.c:59-61` dice "TODO: número de grupo y licencia" — detalle menor | Justificar la diferencia `-u` servidor vs cliente en el informe |
| RNF8 | Librerías de terceros con licencia OSI y aprobación de cátedra | **Parcial** | `README.md:107-110` atribuye correctamente: "Base de código de la cátedra (`src/lib/` y partes de `src/server/`, `src/socks5/`) de Juan F. Codagnone — Protocolos de Comunicación, ITBA". Código de cátedra está permitido con atribución (AGENTS.md §8). Sin embargo: no hay evidencia de que se haya publicado la secuencia en el foro de discusión para los fragmentos utilizados, según lo exige el enunciado §2.8 | Verificar/publicar la secuencia en el foro si se utilizan fragmentos de código propios de terceros |
| RNF9 | Decisiones de diseño razonables ante ambigüedades | **No verificado** | `docs/plan-tp.md` y `docs/fase0-reparto.md` existen pero no fueron leídos en esta revisión. Las decisiones de transport (texto vs binario) están justificadas en `docs/mgmt-rfc.txt`. Algunas ambigüedades (p. ej. IPv6 en listener, `MSG_NOSIGNAL` en macOS) están manejadas con comentarios en el código | Verificar que el informe documente decisiones de diseño (ausente hasta ahora) |

---

## Sección 3: Condiciones de aprobación (§3 de la consigna)

| Condición | Estado | Detalle |
|-----------|--------|---------|
| Material entregado completo (informe + README + código) | **No cumple** | `docs/informe.md` / PDF **no existe**; `README.md:23` lo marca como "pendiente". El informe es condición explícita de aprobación ("no se puede corregir si falta el informe"). README existe y está completo. Código fuente completo y compilable. |
| Solo librerías permitidas | **Cumple** | Solo se usa código de la cátedra (Juan F. Codagnone, atribuido) y stdlib POSIX. No hay dependencias externas salvo `check` para tests unitarios (OSI-licensed). |
| I/O no bloqueante correcta (condición de aprobación) | **Cumple con reserva** | El camino principal (connect, accept, recv, send) es no bloqueante y por suscripción al selector. La reserva es el bug T3 de pipelining en la transición HELLO→AUTH: en el caso de que auth bytes lleguen en el mismo segmento TCP que el hello, la máquina de estados queda bloqueada esperando más bytes hasta que el cliente reintenta. No es un bloqueo del thread selector (que sigue sirviendo otras conexiones), sino una conexión individual que no avanza. Los docentes podrían considerarlo una falla de I/O parcial o un comportamiento aceptable según la implementación del cliente de prueba. |
| Lecturas/escrituras parciales correctas (condición de aprobación) | **Cumple** | `recv_to_buffer` y `send_from_buffer` en `src/socks5/socks5nio.c:35-63` manejan correctamente `EAGAIN`/`EWOULDBLOCK`/`EINTR` y avanzan buffers con lo que haya. `copy.c` maneja half-close (`SHUT_WR`) correctamente. Los parsers de hello, auth y request son incrementales. |
| Sumar 4 puntos sobre 10 | **En riesgo** | Ver Sección 4. |

---

## Sección 4: Resumen ejecutivo

- **Falta el informe**: es la condición de aprobación más crítica en este momento. `docs/informe.md` no existe ni hay PDF. Sin informe no se puede corregir según el enunciado §3. Debe entregarse con las 11 secciones en orden, incluyendo pruebas de stress.

- **Management no conectado al binario**: `src/mgmt/mgmt.c` y `src/mgmt/mgmt_parse.c` existen y están implementados, pero no figuran en `Makefile` (ALL_SRCS) y `main.c` usa un stub `passive_accept` en vez de `mgmt_passive_accept`. Dos líneas en el Makefile y una sustitución en main.c conectarían todo. Esto bloquea RF6 (métricas via management), RF7 (gestión de usuarios en runtime) y la verificación de RNF5 (cliente funcional).

- **REP code incorrecto para ECONNREFUSED (RF5)**: `connecting_write_ready` captura el error de `getsockopt` pero lo descarta al llamar `connecting_try_next`, que reinicializa `last_err = EHOSTUNREACH`. El cliente recibe `0x04` en vez de `0x05`. Fix puntual en `src/socks5/connecting.c` (~3 líneas).

- **Access log incompleto (RF8)**: timestamps son fijos (hora de compilación, macro `__DATE__`/`__TIME__` en logger), no hay destino en la línea de log. Un admin no podría responder "¿quién se conectó a example.com a las 15:30?". Requiere reemplazar el uso de `__DATE__`/`__TIME__` por `time(NULL)` y agregar el campo destino al formato de `accesslog_write`.

- **Métricas stub (RF6)**: `src/server/metrics.c` tiene todas las funciones vacías. Las llamadas desde `copy.c` y `socks5nio.c` existen pero no acumulan nada. Las métricas que muestra `mgmt.c` son variables locales desconectadas de los contadores reales.

- **Bug de pipelining TCP (RNF2 / condición de aprobación)**: si el cliente envía el handshake hello y los bytes de auth en el mismo segmento TCP, la conexión se bloquea hasta que el cliente envía más datos. Verificado en T3. El evaluador podría detectarlo con un cliente que envíe todo de una sola vez.

- **README desactualizado**: el README dice "Fase 0 (base que compila). Todavía no hay SOCKS" (línea 8-9), cuando el proxy SOCKS funciona correctamente (T1 exitoso). Actualizar el estado antes de la entrega.

- **Clang warning pendiente**: T7 indica 1 warning en clang. El código usa `-Wgnu-zero-variadic-macro-arguments` implícitamente vía la macro `LOG`; el `README` y el AGENTS mencionan que se corrigió la macro, pero la condición exacta requiere correr clang localmente para confirmar el warning específico. No es condición de aprobación pero resta prolijidad.
