# Devolución pre-entrega: estado y plan priorizado

Proxy SOCKSv5 en C11 — non-blocking I/O con pselect. Primera entrega.

---

## Sección 1: Estado de cada observación

#### Observación 1: Flag -g y warning de clang
- **Estado**: Pendiente
- **Evidencia**: `Makefile:6` — `CFLAGS = -std=c11 -Wall -Wextra -pedantic -g -D_POSIX_C_SOURCE=200112L -pthread`. El flag `-g` está en `CFLAGS` base, no solo en `make debug`. El warning de clang fue identificado en `src/socks5/request.c:199`: `buffer_write_adv(b, len)` donde `len` es `size_t` y `buffer_write_adv` declara el segundo parámetro como `ssize_t` (`buffer.h:112`). Clang emite un warning de conversión implícita `size_t` → `ssize_t` con `-Wconversion` o similar bajo `-Wextra`. gcc lo silencia porque tolera esa conversión en muchos targets; clang lo reporta explícitamente.
- **Análisis**: Dos problemas independientes: (a) `-g` siempre activo impide al compilador aplicar optimizaciones máximas; (b) el warning de tipo indica una conversión signed/unsigned que, aunque inofensiva aquí (len < INT_MAX), debe corregirse para compilar limpio con clang.

---

#### Observación 2: IPv4, IPv6, FQDN y reintento de addresses
- **Estado**: Resuelto
- **Evidencia**: Docente: "Funciona IPv4, IPv6 y FQDN, y si un dominio resuelve a varias direcciones reintentan con la siguiente. Bien que el servidor escuche también en IPv6." Confirmado en `connecting.c:63-100`: el `while(s->origin_resolution_current != NULL)` itera sobre todas las addrinfo antes de rendirse. `main.c:172-177`: escucha en `0.0.0.0` y `::` por separado.
- **Análisis**: Funcionalidad completa. Ninguna acción requerida.

---

#### Observación 3: Greet+auth en una escritura (TCP pipelining)
- **Estado**: Pendiente
- **Evidencia**: Test ejecutado — se envió `b'\x05\x01\x02\x01\x04hola\x03123'` (hello + auth en un solo sendall). Se obtuvieron solo 2 bytes (0502, respuesta del greet). Los bytes de auth ya presentes en el buffer no fueron procesados hasta que el cliente enviase nuevos datos. El servidor quedó esperando en pselect.
- **Análisis**: Raíz en `socks5nio.c:112-126` (`hello_write`): cuando termina de enviar el greet llama `selector_set_interest_key(key, OP_READ)` y retorna `AUTH_READ`. La STM transiciona al estado `AUTH_READ`. Sin embargo, el kernel ya entregó los bytes de auth en el recv anterior y no hay más datos en el socket. `pselect` no vuelve a disparar OP_READ para ese fd. `auth_read` (`socks5nio.c:150-178`) nunca es invocado. La solución requiere que, después de cada transición de estado donde el nuevo estado es un estado de lectura, se verifique si el buffer ya tiene datos y, de ser así, se llame inmediatamente al `on_read_ready` del nuevo estado sin esperar al selector.

---

#### Observación 4: ECONNREFUSED devuelve REP 0x04 en vez de 0x05
- **Estado**: Pendiente
- **Evidencia**: `curl -v -x socks5://hola:123@127.0.0.1:1080 http://127.0.0.1:9/` → "Can't complete SOCKS5 connection to 127.0.0.1. (4)". curl error 4 = REP 0x04 = host unreachable. El correcto para puerto cerrado es REP 0x05 = connection refused.
- **Análisis**: Raíz en `connecting.c:57-59`: `connecting_try_next` declara `int last_err = EHOSTUNREACH` al inicio de cada llamada. `connecting_write_ready` (`connecting.c:106-126`) detecta `ECONNREFUSED` via `getsockopt(SO_ERROR)` pero no persiste ese error antes de llamar a `connecting_try_next`. En `connecting_try_next` el error se reinicia a `EHOSTUNREACH`. Cuando no quedan más addresses, `errno_to_reply(EHOSTUNREACH)` devuelve `SOCKS_REPLY_HOST_UNREACHABLE` (0x04). La función `errno_to_reply` en `connecting.c:16-25` mapea correctamente `ECONNREFUSED → SOCKS_REPLY_CONNECTION_REFUSED` (0x05), pero nunca recibe ese valor.

---

#### Observación 5: Timeout propio para connect
- **Estado**: Pendiente
- **Evidencia**: Docente: "Si el origen no responde, el cliente espera algo más de 2 minutos hasta que vence el connect del sistema operativo." `connecting.c:14` define `#define CONNECT_TIMEOUT_SEC 30` pero no hay ninguna llamada a ninguna API de timeout del selector ni registro de alarma para ese fd.
- **Análisis**: El timeout de `pselect` de 10 segundos es el timeout del loop del selector, no de connect. No existe código que, al transcurrir `CONNECT_TIMEOUT_SEC` sin que el fd de origen sea writable, cancele el connect y reintente con la siguiente dirección. La constante está definida como recordatorio (el comentario dice "TODO: reemplazar por config_get()") pero no está implementada.

---

#### Observación 6: Ciclo select→read→select→write
- **Estado**: Pendiente
- **Evidencia**: Docente mostró strace: `pselect` detecta legible fd 5 → `recvfrom(5, "E", ...)` → segundo `pselect` detecta escribible fd 6 → `sendto(6, "E", ...)`. Dos iteraciones del selector por cada byte.
- **Análisis**: En `copy.c:64-68`: después de `buffer_write_adv(d->rb, n)`, el código hace `d->other->duplex |= OP_WRITE` y llama `selector_set_interest(key->s, *d->other->fd, d->other->duplex)`. Esto solo registra el interés OP_WRITE; la escritura ocurre en la siguiente iteración del selector cuando `copy_write_ready` es disparado. La mejora sería intentar `send()` directamente dentro de `copy_read_ready` y solo registrar OP_WRITE si devuelve EAGAIN.

---

#### Observación 7: SIGINT corta conexiones activas (no graceful)
- **Estado**: Pendiente
- **Evidencia**: Descarga de 50MB a ~300KB/s con SIGINT a los 2 segundos → curl transfirió ~1MB de 50MB y se cortó. Servidor se detuvo y cerró todas las conexiones activas en lugar de drenarlas.
- **Análisis**: `main.c:183-200`: el loop `while(!done)` termina inmediatamente cuando `done=1`. Luego `selector_destroy` (`selector.c:310-332`) itera todos los items registrados y llama `selector_unregister_fd` para cada uno, que a su vez llama `handle_close`, que en `socks5nio.c:506-519` llama `close(key->fd)`. No hay mecanismo para: (a) dejar de aceptar nuevas conexiones mientras se drena, (b) continuar el loop hasta que no queden conexiones en estado COPY. El comportamiento correcto sería desregistrar los sockets pasivos al recibir SIGINT y continuar el loop mientras haya conexiones activas.

---

#### Observación 8: Access log sin timestamp de runtime ni destino
- **Estado**: Pendiente
- **Evidencia**: Todas las líneas del log tienen el mismo timestamp (`04:16:31` = hora de compilación). No hay campo de destino (host:port). Formato: `Dec 7 2026 04:16:31 INFO: src/server/accesslog.c:10, access: user=hola client=127.0.0.1:36292 atyp=1 rep=0`.
- **Análisis**: `accesslog.c:5-12`: stub provisorio. Usa `LOG(INFO, ...)` que llama al logger de la cátedra, el cual imprime `__DATE__` y `__TIME__` (macros resueltas en tiempo de compilación). El macro `LOG` no recibe ningún timestamp de runtime. Adicionalmente, la firma de `accesslog_write` recibe `const struct request *req` que contiene el destino (`req->dest`, `req->dest_port`, `req->atyp`), pero la implementación actual no los imprime. Tampoco se imprimen bytes transferidos.

---

#### Observación 9: Management no conectado al servidor
- **Estado**: Pendiente
- **Evidencia**: `./mgmt-client -u hola -p 123 metrics` → "banner inválido o conexión cerrada por el servidor". El servidor cierra la conexión inmediatamente.
- **Análisis**: `main.c:34,165-168`: el handler `mng_handler` usa `passive_accept` (marcado explícitamente con `// TODO Parte D: reemplazar por mgmt_passive_accept`). `passive_accept` acepta la conexión y la cierra de inmediato (`main.c:51`). El Makefile `SERVER_SRCS` (líneas 24-29) no incluye `src/mgmt/mgmt.c` ni `src/mgmt/mgmt_parse.c`, por lo que aunque se cambiara el handler, el código de mgmt no se compilaría en el binario.

---

#### Observación 10: Management suma a métricas del proxy
- **Estado**: **Resuelto** (commits `0c05434` y `4fa2b33`)
- **Evidencia**: El struct `g_metrics` fue eliminado completamente de `mgmt.c`. Las llamadas `g_metrics.historicas++`, `g_metrics.concurrentes++`, `g_metrics.concurrentes--`, `g_metrics.bytes_totales += n` y `g_metrics.fallos_auth++` fueron removidas de `mgmt_passive_accept`, `mgmt_close`, `mgmt_read` y el handler de auth fallido respectivamente. `metrics_get` ahora hardcodea `"conexiones_historicas=0\nconexiones_concurrentes=0\nbytes_totales=0\nfallos_auth=0\n"` sin leer ningún struct local.
- **Análisis**: La solución adoptada va más allá de lo previsto: en lugar de separar los contadores de mgmt de los del proxy, se eliminaron todos los contadores del módulo de management. Cuando obs.9 sea resuelta, `mgmt_passive_accept` no contaminará los conteos SOCKS. El comando `METRICS` responderá ceros hasta que `metrics.c` sea implementado (obs.6), lo cual es correcto y esperado — el cero refleja "sin implementar" en lugar de un conteo incorrecto.

---

#### Observación 11: 500 conexiones simultáneas sin problemas
- **Estado**: Resuelto
- **Evidencia**: Docente: "Pude tener 500 conexiones simultáneas sin problemas." Pool de 500 `struct socks5` confirmado en `socks5nio.c:339`: `static const unsigned max_pool = 500`.
- **Análisis**: Funcionalidad correcta. Ninguna acción requerida.

---

#### Observación 12: Throughput de 2100 MB/s
- **Estado**: Resuelto
- **Evidencia**: Docente reportó: "Performance: 2100 MB/s".
- **Análisis**: Resultado excelente. Ninguna acción requerida.

---

## Plan priorizado

### Prioridad Alta (bloquea aprobación o funcionalidad crítica)

#### 1. Greet+auth en una escritura (TCP pipelining)
- **Archivos**: `src/socks5/socks5nio.c` (y posiblemente `src/lib/stm.c`)
- **Enfoque**: Después de que `stm_handler_write` / `stm_handler_read` retornan un nuevo estado que es un estado de lectura, verificar si el buffer de lectura asociado (`read_buffer`) ya tiene datos. De ser así, llamar inmediatamente al `on_read_ready` del nuevo estado sin esperar que pselect dispare. Podría hacerse en el dispatcher de stm o en cada handler que hace transición (en `hello_write` antes de retornar `AUTH_READ`; en `auth_write` antes de retornar `REQUEST_READ`; análogamente en `request_write` si aplica).
- **Riesgo**: Puede haber loops si el handler de lectura retorna el mismo estado sin consumir datos; revisar que siempre avance o que se limite la recursión a 1 nivel.
- **Verificación**: Python test enviando greet+auth juntos → debe recibir 4 bytes (2 del greet + 2 del auth) sin enviar datos adicionales.

#### 2. errno a REP code correcto (ECONNREFUSED → 0x05)
- **Archivos**: `src/socks5/connecting.c`
- **Enfoque**: En `connecting_write_ready` (línea 106), guardar el valor de `err` de `getsockopt` en un campo del struct `socks5` (p.ej. `s->last_connect_error`) antes de llamar `connecting_try_next`. En `connecting_try_next`, inicializar `last_err` con `s->last_connect_error` en lugar de `EHOSTUNREACH` cuando ya existe un error previo del intento anterior.
- **Riesgo**: Bajo. Cambio puntual, no afecta otros caminos.
- **Verificación**: `curl -x socks5://...@127.0.0.1:1080 http://127.0.0.1:9/` → debe devolver REP 0x05 (curl error "5" en vez de "4").

#### 3. Cablear management al servidor
- **Archivos**: `src/server/main.c` (reemplazar `passive_accept` por `mgmt_passive_accept` en `mng_handler`), `Makefile` (agregar `src/mgmt/mgmt.c` y `src/mgmt/mgmt_parse.c` a `SERVER_SRCS`)
- **Enfoque**: Reemplazar el TODO en `main.c:34-52` con la llamada a `mgmt_passive_accept`. Agregar los archivos de mgmt al Makefile. Llamar a `mgmt_init(admin_user, admin_pass)` durante el arranque con las credenciales del admin parseadas de los args. Revisar que mgmt.c y users.h compartan la misma tabla de usuarios (ver obs.10 antes de hacer el reemplazo de stubs).
- **Riesgo**: mgmt.c usa stubs propios para usuarios y métricas. Si se reemplazan por las APIs reales sin cuidado, se contamina el conteo de métricas (ver obs.10).
- **Verificación**: `mgmt-client -u admin -p pass metrics` debe devolver el banner `MGMT 1.0` y luego responder al comando.

---

### Prioridad Media (impacta nota)

#### 4. Access log real (timestamp de runtime y campo destino)
- **Archivos**: `src/server/accesslog.c`
- **Enfoque**: Reemplazar la llamada a `LOG(INFO, ...)` por una escritura directa a stderr o a un archivo de log usando `time(NULL)` + `strftime` para el timestamp de runtime. Agregar el destino extrayendo `req->atyp`, `req->dest` y `req->dest_port` de la estructura `request`. Opcionalmente agregar bytes transferidos si el campo está disponible en la firma o se agrega a ella.
- **Riesgo**: Bajo. No afecta la lógica de proxy.
- **Verificación**: Dos conexiones distintas separadas por al menos 1 segundo deben tener timestamps distintos. Cada línea debe incluir el host/IP destino y el puerto.

#### 5. Timeout propio para connect
- **Archivos**: `src/socks5/connecting.c` (usar `CONNECT_TIMEOUT_SEC 30` ya definido), `src/lib/selector.c` o `selector.h` (verificar si existe API de timeout por fd)
- **Enfoque**: Al registrar el fd de origen con OP_WRITE en `connecting_try_next`, registrar también el instante de inicio con `clock_gettime`. En `connecting_write_ready`, si el `getsockopt` no fue llamado aún (pselect retornó por timeout general), comparar el tiempo transcurrido. Alternativa: usar el timeout de 10 segundos del selector como oportunidad para detectar connects expirados chequeando `clock_gettime` en `selector_select` o en un callback de timeout.
- **Riesgo**: Requiere modificar el selector o implementar timeouts manuales. Moderado.
- **Verificación**: Conexión a IP que filtra (no responde) → REP en aproximadamente 30 segundos en lugar de 2 minutos.

#### 6. Métricas implementadas (no stubs)
- **Archivos**: `src/server/metrics.c`, `src/server/metrics.h`
- **Enfoque**: Implementar contadores con variables estáticas: `static unsigned long hist_conns, curr_conns, total_bytes_c2o, total_bytes_o2c, auth_fails, rep_counts[256]`. Las funciones `metrics_conn_open/close`, `metrics_bytes`, `metrics_auth_fail` y `metrics_rep` ya son llamadas desde `socks5nio.c`, `copy.c` y `auth.c`; solo falta llenar sus cuerpos.
- **Riesgo**: Bajo. Las firmas ya existen y los call sites ya están.
- **Verificación**: Tras hacer tráfico, `mgmt-client ... metrics` (una vez resuelta obs.9 y conectada a las métricas reales) debe devolver valores no cero.

#### 7. Graceful shutdown con SIGINT
- **Archivos**: `src/server/main.c`
- **Enfoque**: Cuando `done=1`, en lugar de salir del loop inmediatamente: (a) desregistrar o ignorar los sockets pasivos de SOCKS y management para no aceptar conexiones nuevas; (b) continuar el loop mientras haya conexiones activas. Necesita un contador de conexiones activas — `metrics_conn_open/close` ya se llaman desde `socks5_new` y `socks5_unref`; con métricas implementadas (obs.6) se puede consultar `curr_conns`. Alternativamente, agregar `static int active_socks_count` directamente en `socks5nio.c`.
- **Riesgo**: Necesita coordinación con obs.6 (métricas). Sin las métricas, requiere un contador propio.
- **Verificación**: Descarga lenta + SIGINT → curl termina limpio sin "end of response with X bytes missing"; el servidor se cierra sólo después de que todas las conexiones terminan.

---

### Prioridad Baja

#### 8. Ciclo select→read→write (eliminar select intermedio)
- **Archivos**: `src/socks5/copy.c`
- **Enfoque**: En `copy_read_ready`, después de `buffer_write_adv(d->rb, n)` (línea 65), intentar escribir directamente en el otro fd: llamar `send(*d->other->fd, ...)`. Si devuelve EAGAIN registrar OP_WRITE y retornar; si no, limpiar OP_WRITE del interés del otro fd. Solo registrar OP_WRITE en el selector cuando sea estrictamente necesario.
- **Riesgo**: La lógica de duplex y half-close es delicada. Testear cuidadosamente los edge cases: cierre de un lado, buffer lleno, múltiples bytes pendientes.
- **Verificación**: strace muestra que un paquete de datos pasa de read a write dentro de la misma iteración del selector (sin un segundo pselect intermedio).

#### 9. Flag -g y warning de clang
- **Archivos**: `Makefile`, `src/socks5/request.c`
- **Enfoque**: Mover `-g` fuera de `CFLAGS` base; ya existe `make debug` con sanitizers, puede incluir `-g` allí. Corregir `request.c:199`: `buffer_write_adv(b, (ssize_t) len)` o cambiar el tipo de `len` a `ssize_t` donde sea apropiado.
- **Riesgo**: Ninguno.
- **Verificación**: `CC=clang make 2>&1 | grep -i warning` → 0 warnings. `make` sin flags extra produce binario sin debug symbols.

#### 10. Management no suma a métricas del proxy
- **Estado**: **Resuelto** (ver obs.10)
- El struct `g_metrics` fue eliminado de `mgmt.c`. Al cablear mgmt (obs.3), no hay riesgo de contaminar los conteos SOCKS — `mgmt_passive_accept` ya no llama ninguna función de métricas. No se requiere acción adicional en este ítem.
