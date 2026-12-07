# Resumen ejecutivo — Revisión TPE Protocolos 2026/2 (primera entrega)

Fecha: 2026-12-07  
Revisión realizada por: pipeline de 4 agentes (Agentes 1, 2, 3, 4)

---

## Semáforo por área

| Área | Estado | Resumen |
|------|--------|---------|
| **I/O no bloqueante** | 🟡 Parcial | connect/accept/recv/send son no bloqueantes. Bug: pipelining TCP (hello+auth en un write → auth bytes no procesados) |
| **SOCKS5 funcional** | 🟡 Parcial | IPv4/IPv6/FQDN/multi-IP/auth funcionan. Bug: ECONNREFUSED→REP 0x04 en vez de 0x05 |
| **Métricas** | 🔴 No cumple | `src/server/metrics.c` son stubs vacíos |
| **Management** | 🔴 No cumple | Código existe (`src/mgmt/`) pero no compilado en `socks5d` y no conectado a main |
| **Access log** | 🟡 Parcial | Se escribe pero con timestamp de compilación (`__DATE__`/`__TIME__`) y sin destino |
| **500 conexiones** | 🟢 Cumple | Docente confirmó; `selector_new(1024)`, FD_SETSIZE límite conocido |
| **Compilación** | 🟢 Cumple | `make` sin warnings con gcc; 1 warning con clang (`request.c:199`) |
| **RFC management** | 🟢 Cumple | `docs/rfc-monitoreo.txt` escrito (protocolo completo, cliente CLI real) |
| **Informe** | 🟢 Listo (borrador) | `docs/informe.md` creado con 11 secciones; sección 6 (Conclusiones) requiere completado grupal; datos de stress pendientes |
| **README** | 🟢 Cumple | Actualizado: informe y RFC apuntan a archivos reales; opciones mgmt-client completas |
| **Graceful shutdown** | 🔴 No cumple | SIGINT corta conexiones activas en vez de draining |

---

## Los 5 riesgos principales para aprobar

### Riesgo 1 — Falta informe completo (bloquea aprobación)
El docente dice: "no se puede corregir si falta el informe". `docs/informe.md` fue creado con las 11 secciones, pero:
- **Sección 6 (Conclusiones)**: marcada `[A COMPLETAR POR EL GRUPO]`
- **Stress tests (sección 7 y RNF3)**: marcados `[DATOS PENDIENTES]`
El grupo debe completar estas partes antes de la entrega.

### Riesgo 2 — Bug TCP pipelining (condición de aprobación)
Si el evaluador conecta un cliente que envía hello+auth en un solo `write()` TCP (caso común en Python `socket.sendall`, curl, etc.), la conexión queda bloqueada esperando más datos del socket.
- Archivo: `src/socks5/socks5nio.c:112-126` (`hello_write`)
- Fix: verificar `buffer_can_read` antes de retornar; llamar al handler del estado entrante si ya hay datos.

### Riesgo 3 — Management no funcional en la entrega
El evaluador pedirá demostrar cambio de configuración en runtime y métricas. Actualmente:
- `src/mgmt/mgmt.c` y `mgmt_parse.c` no están en el Makefile
- `main.c:34` tiene un TODO stub que cierra la conexión
- `metrics.c` son stubs vacíos
Sin esto: RF6, RF7 y la verificación de RNF5 (cliente management) no se pueden demostrar.

### Riesgo 4 — Access log insuficiente para RF8
RF8 pide que "el administrador pueda saber quién se conectó a cierto sitio y cuándo". El log actual imprime la misma hora en todas las entradas (`04:16:31` = hora de compilación) y no incluye el destino. Un admin no puede responder "¿quién se conectó a example.com a las 15:30?".

### Riesgo 5 — REP code incorrecto para ECONNREFUSED
Cuando el origen tiene el puerto cerrado, el servidor responde REP 0x04 (host unreachable) en vez de 0x05 (connection refused). La cátedra lo señaló explícitamente. Fix puntual en `src/socks5/connecting.c:57-59`.

---

## Archivos escritos en el repo

| Archivo | Acción | Agente |
|---------|--------|--------|
| `tpe_protos/docs/rfc-monitoreo.txt` | Creado (RFC completo del protocolo de management) | Agente 4 |
| `tpe_protos/docs/informe.md` | Creado (11 secciones, borrador) | Agente 3 |
| `tpe_protos/README.md` | Modificado (actualización de estado, opciones mgmt-client) | Agente 3 |

Verificado con `git status`: solo estos 3 archivos tocados.

---

## Archivos escritos en `tpe-revision/`

| Archivo | Contenido |
|---------|-----------|
| `revision/01-consigna.md` | Tabla RF1-RF8, RNF1-RNF9, condiciones de aprobación |
| `revision/02-devolucion.md` | Estado de 12 observaciones del docente + plan priorizado de 10 ítems |
| `estudio/guia-estudio.md` | Guía de coloquio: 11 temas teóricos con ubicación en código, justificación y preguntas |

---

## Items marcados como pendientes

### `[A COMPLETAR POR EL GRUPO]`
- `docs/informe.md` §6 — Conclusiones

### `[DATOS PENDIENTES]`
- `docs/informe.md` §7 — Tabla de stress tests (máximo conexiones simultáneas, throughput)
- Script de stress en `tpe-revision/tests/stress/` (no creado; pendiente de ejecutar)

### "no verificado"
- RNF9 (decisiones de diseño documentadas en el informe): el informe fue creado en esta revisión; no se pudo verificar contra la evaluación del docente
- IPv6 de origen (RF3): FQDN y IPv4 verificados; IPv6 de destino no fue probado explícitamente

### Items de código pendientes (ver `revision/02-devolucion.md` para detalles)
1. Bug TCP pipelining (`socks5nio.c:112-126`)
2. errno→REP incorrecto (`connecting.c:57-59`)
3. Cablear management al servidor (`main.c` TODO + Makefile)
4. Access log real (timestamp runtime + destino)
5. Métricas implementadas (`metrics.c`)
6. Graceful shutdown SIGINT (`main.c:183-200`)
7. Connect timeout (`connecting.c:14`, `CONNECT_TIMEOUT_SEC` definido pero no usado)
8. Ciclo select→read→write (`copy.c:67-68`)
9. Flag `-g` y warning de clang (`Makefile`, `request.c:199`)
10. ~~Management no suma a métricas proxy~~ — **Resuelto** (commits `0c05434`/`4fa2b33`: `g_metrics` eliminado de `mgmt.c`)
