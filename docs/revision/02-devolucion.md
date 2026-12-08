# Devolución pre-entrega: estado de cada observación

Proxy SOCKSv5 en C11, con I/O no bloqueante sobre pselect. Primera entrega.

Última actualización: 2026-12-07, branch `fix/pre-entrega-correcciones`. Todas las
observaciones del docente están resueltas. Cada una se verificó en macOS y en Linux (Debian 12,
gcc 12 y clang 14). Lo que sigue pendiente del proyecto está al final, en "Pendientes".

> Historial: la versión anterior de este archivo (commit `d0e0e56`) era el diagnóstico inicial
> con un plan priorizado. El diagnóstico de la observación 1 estaba equivocado (ver abajo).

---

## Resumen

| Obs. | Tema | Estado | Commits |
|---|---|---|---|
| 1 | Flag `-g` y warning de clang | Resuelto | `5818e43`, `00f2b51` |
| 2 | IPv4, IPv6, FQDN y reintento | Ya estaba bien (docente) | — |
| 3 | Greet + auth en una escritura (pipelining) | Resuelto | `0f98331`, `ce2a540`, `99994a6` |
| 4 | `ECONNREFUSED` respondía REP 0x04 | Resuelto | `4d8c16f` |
| 5 | Timeout propio para connect | Resuelto | `b1df022` |
| 6 | Ciclo select → read → select → write | Resuelto | `a0981a3` |
| 7 | SIGINT cortaba conexiones activas | Resuelto | `f4d4225` |
| 8 | Access log sin hora real ni destino | Resuelto | `c247a72`, `7f7bdd4`, `d1ee055`, `ff8c1c0` |
| 9 | Management no conectado | Resuelto | `d419933`, `bb73066` |
| 10 | Management sumaba a las métricas del proxy | Resuelto | `0c05434`, `4fa2b33` |
| 11 | 500 conexiones simultáneas | Ya estaba bien (docente) | — |
| 12 | Throughput ~2100 MB/s | Ya estaba bien (docente); no bajó | — |

---

## Detalle por observación

#### Observación 1: Flag -g y warning de clang
- **Estado**: Resuelto (`5818e43`, `00f2b51`).
- **Causa real**: clang con `-pedantic` avisaba `-Wnewline-eof`, porque a 9 archivos les faltaba
  el salto de línea final (`mgmt.c`, `mgmt.h`, `mgmt_parse.{c,h}`, `logger.h`,
  `tcpServerUtil.{c,h}`, `src-client/args.c`, `test/mgmt_parse_test.c`). El diagnóstico anterior
  (`buffer_write_adv(b, len)` en `request.c`) estaba equivocado: esa conversión
  `size_t` → `ssize_t` solo avisa con `-Wsign-conversion`, que no usamos, y la línea sigue igual
  sin generar warnings.
- **Cambios**:
  - Se agregó el salto de línea final a esos archivos.
  - `Makefile`: `CFLAGS` de entrega con `-O2` y sin `-g`. `make debug` usa `-g -O0` más
    ASan/UBSan.
  - Con `-O2`, gcc 12 en Linux mostró dos warnings más que en macOS no aparecían:
    `-Wmaybe-uninitialized` en `parser_utils.c` (código de la cátedra, corregido con un
    comentario `// FIX:`) y `-Wformat-truncation` en `errbuf` de `mgmt-client`.
- **Verificación**: `make clean && make CC=gcc` y `make clean && make CC=clang` dan
  **0 warnings** en Linux y en macOS.

---

#### Observación 2: IPv4, IPv6, FQDN y reintento de direcciones
- **Estado**: Ya estaba bien según el docente.
- **Evidencia**: `connecting.c` recorre todas las `addrinfo` antes de rendirse; `main.c` escucha
  en `0.0.0.0` y `::` por separado.
- **Regresión**: se volvió a probar destino IPv6, cliente IPv6 y FQDN (`localhost`); todos
  dieron 200.

---

#### Observación 3: Greet + auth en una escritura (pipelining TCP)
- **Estado**: Resuelto en dos pasos.
  1. `0f98331` / `ce2a540` (grupo): al terminar de escribir una respuesta, `socksv5_write`
     procesa lo que ya hay en `read_buffer` sin esperar otro evento (AUTH_READ, REQUEST_READ).
  2. `99994a6`: los estados de lectura hacían `recv()` **antes** de mirar el buffer. Si el
     cliente mandaba todo y cerraba su lado de escritura, el `recv` devolvía EOF y se abortaba
     la conexión aunque el mensaje ya estuviera entero. Ahora `fill_if_empty()` consume primero
     lo que hay en el buffer y solo lee del socket si está vacío (en hello, auth y request).
- **Verificación**:
  - `(printf '\x05\x01\x02\x01\x04hola\x03123'; sleep 2) | ncat 127.0.0.1 1080 | xxd -p` →
    `05020100`.
  - Greet + auth + request juntos y cierre de escritura → `05020100` + `0505…`.
  - Mensajes enviados de a 1 byte → `05020100`.

---

#### Observación 4: ECONNREFUSED devolvía REP 0x04 en vez de 0x05
- **Estado**: Resuelto (`4d8c16f`).
- **Cambio**: `connecting_failed` guarda el error del connect asíncrono en `s->origin_err`, y
  `connecting_try_next` arranca con ese valor en lugar de `EHOSTUNREACH` fijo. Si se prueban
  varias direcciones y fallan todas, el REP corresponde al error de la última.
- **Verificación**: `curl -x socks5://hola:123@127.0.0.1:1080 http://127.0.0.1:9/` →
  `curl: (97) … (5)`. El access log registra `rep=0x05`.

---

#### Observación 5: Timeout propio para connect
- **Estado**: Resuelto (`b1df022`, decisión D10).
- **Cambio**: `connect_timeout` por intento (10 s por defecto, de 1 a 300, configurable en
  caliente con `CONFIG SET connect_timeout`). El selector despierta como mucho cada 1 s y
  `socksv5_check_timeouts` da por fallido el connect vencido (`ETIMEDOUT`): se prueba la
  siguiente dirección y, si no quedan, se responde REP 0x06. También se agregó `idle_timeout`
  (300 s por defecto) para las conexiones sin tráfico.
- **Verificación**: `curl … http://10.255.255.1:80/` → `(97) … (6)` a los 10 s.
  `test/timeouts_smoke.py` cubre además el cambio en caliente sobre un connect en curso.

---

#### Observación 6: Ciclo select → read → select → write
- **Estado**: Resuelto (`a0981a3`).
- **Cambio** (`copy.c`):
  - Después de un `recv()` se intenta el `send()` al otro lado en el momento. Solo si la
    escritura es parcial o da `EAGAIN` se registra `OP_WRITE` y se espera al select.
  - El interés de cada fd se calcula a partir del estado (`copy_update_interest`). Si el buffer
    de un lado se llena, se deja de leer de ese lado (**backpressure**). Antes quedaba `OP_READ`
    prendido con el buffer lleno y el select despertaba sin poder leer.
  - Hay flags propios para EOF (`read_closed`) y para el half-close (`write_closed`). La
    conexión termina cuando los dos lados hicieron `shutdown(SHUT_WR)`.
- **Verificación**:
  - `strace` en Linux: `recvfrom` seguido de `sendto`, sin `pselect6` en el medio. En la misma
    sesión de eco, `pselect6` baja de 26 a 18.
  - Throughput por loopback (4 GB, mediana de 5 corridas intercaladas): Linux de 1725 a
    1932 MB/s; macOS de 1345 a 1468 MB/s.
  - Integridad: el SHA-256 de 50 MB aleatorios coincide al bajar, al bajar con un lector lento
    (`--limit-rate`) y al subir.

---

#### Observación 7: SIGINT cortaba conexiones activas
- **Estado**: Resuelto (`f4d4225`).
- **Cambio** (`main.c`, `socks5nio.c`):
  - La primera SIGINT/SIGTERM desregistra los sockets pasivos (SOCKS IPv4/IPv6 y management) y
    el loop sigue hasta que `socksv5_active_count() == 0`.
  - La segunda señal fuerza la salida inmediata.
  - Decisión: las sesiones de management abiertas no frenan el apagado, porque son
    interactivas y podrían retenerlo indefinidamente. Las cierra `selector_destroy` al final.
    El idle timeout garantiza que las conexiones SOCKS colgadas terminen.
- **Verificación**:
  - Descarga de 40 MB a 10 MB/s con SIGINT a mitad: termina completa (exit 0), una conexión
    nueva durante el drenado se rechaza y el server sale solo.
  - Con la segunda señal, el server sale al instante.
  - Valgrind en Linux con salida por SIGINT: 0 leaks y ningún fd abierto aparte de los
    estándar.

---

#### Observación 8: Access log sin hora real ni destino
- **Estado**: Resuelto.
- **Cambios**:
  - `c247a72`, `7f7bdd4`, `d1ee055` (D1–D3): archivo propio (`-A`, por defecto `access.log`)
    en lugar del logger de debug. Una línea por evento, en formato `clave=valor`, con hora real
    ISO-8601 en UTC (`time` + `strftime`), usuario, IP:puerto del cliente, tipo de dirección,
    destino pedido, IP a la que se conectó el proxy y REP. También se registran las auth
    fallidas. El buffer se vuelca una vez por vuelta del selector.
  - `ff8c1c0`: comando de management **`ACCESSLOG [n]`** con las últimas n líneas (se guardan
    64 en un arreglo circular en memoria), subcomando `mgmt-client accesslog [n]`, RFC
    actualizado y tests.
- **Ejemplo**:
  ```
  2026-12-07T18:05:53Z event=request user=hola client=127.0.0.1:50020 atyp=fqdn dest=localhost:9 ip=127.0.0.1 rep=0x05
  2026-12-07T18:05:53Z event=auth_fail user=mal client=127.0.0.1:50019
  ```

---

#### Observación 9: Management no conectado al servidor
- **Estado**: Resuelto (`d419933`, `bb73066`).
- **Cambio**: `main.c` registra `mgmt_passive_accept` y `src/mgmt/` está en el Makefile.
  `METRICS` usa las métricas reales de `metrics.c`, y `USERS` usa la tabla real de `users.c`.
- **Verificación**: `./mgmt-client -u admin -p admin metrics` devuelve las métricas.
  `test/mgmt_smoke.sh` pasa completo.

---

#### Observación 10: Management sumaba a las métricas del proxy
- **Estado**: Resuelto (`0c05434`, `4fa2b33`).
- **Cambio**: el módulo de management no llama a ninguna función de métricas. Las métricas
  (`metrics.c`) las alimenta solo el camino SOCKS.
- **Verificación**: tres conexiones de management seguidas no cambian
  `conexiones_historicas` ni `conexiones_concurrentes`.

---

#### Observación 11: 500 conexiones simultáneas
- **Estado**: Ya estaba bien según el docente.
- **Regresión**: 500/500 conexiones abiertas a la vez y 500/500 con datos, en macOS y en Linux.
  El techo es `FD_SETSIZE` = 1024 (2 fds por conexión).

---

#### Observación 12: Throughput de ~2100 MB/s
- **Estado**: Ya estaba bien según el docente.
- **Regresión**: con el cambio de la observación 6 el throughput no bajó; subió alrededor de un
  10 % en la misma máquina (ver obs. 6). El valor absoluto depende del equipo.

---

## Verificación general

- `make test`: todos los tests unitarios en verde.
- `make smoke` (`test/mgmt_smoke.sh` + `test/timeouts_smoke.py`): todo bien en Linux y en
  macOS. En macOS hace falta un comando `timeout` en el `PATH`, porque el sistema no lo trae.
- Regresión: IPv6 como destino y como cliente, FQDN, auth incorrecta (`User was rejected`) e
  integridad de los datos.

---

## Pendientes (no son observaciones del docente)

1. **Sniffer POP3 sin enganchar**: `src/socks5/pop3_sniffer.c` existe y tiene tests, pero no
   se llama desde `copy.c`, así que no captura tráfico real. Falta invocarlo en COPY cuando el
   puerto destino es 110, respetando `-N` y `CONFIG SET sniffer`. Corresponde a la 2ª entrega.
2. **Informe** (`docs/informe.md`): quedan secciones marcadas `_PENDIENTE_`: §3 problemas
   encontrados (Partes A y D), §6 conclusiones, §7 datos de las pruebas de stress y §11 diseño
   (Partes A/B). Los números de 500 conexiones y de throughput de este archivo sirven como punto
   de partida para §7, pero conviene guardar los scripts de stress en `test/`.
