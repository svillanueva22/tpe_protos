# Resumen ejecutivo — Revisión TPE Protocolos 2026/2 (primera entrega)

Fecha: 2026-12-07  
Revisión realizada por: pipeline de 4 agentes (Agentes 1, 2, 3, 4)

---

## Semáforo por área

Actualizado el 2026-12-07 después de resolver la devolución (branch `fix/pre-entrega-correcciones`).
El detalle de cada observación, con commits y verificación, está en `revision/02-devolucion.md`.

| Área | Estado | Resumen |
|------|--------|---------|
| **I/O no bloqueante** | 🟢 Cumple | connect/accept/recv/send no bloqueantes; DNS en un thread aparte. Pipelining resuelto, también con EOF del cliente |
| **SOCKS5 funcional** | 🟢 Cumple | IPv4/IPv6/FQDN/multi-IP/auth. REP correcto por errno (0x05 con puerto cerrado, 0x06 por timeout) |
| **Métricas** | 🟢 Cumple | `metrics.c` real: conexiones, pico, bytes por sentido, auth ok/fallidas, conteo por REP |
| **Management** | 🟢 Cumple | Conectado en `main.c`; `METRICS`, `ACCESSLOG`, `USERS`, `CONFIG`; no toca las métricas del proxy |
| **Access log** | 🟢 Cumple | Archivo con hora real ISO-8601, cliente, destino, IP y REP; consultable con `ACCESSLOG [n]` |
| **Timeouts** | 🟢 Cumple | `connect_timeout` (10 s) e `idle_timeout` (300 s), configurables en caliente |
| **Copia** | 🟢 Cumple | read → write inmediato, backpressure y half-close; el throughput no bajó |
| **500 conexiones** | 🟢 Cumple | 500/500 verificado; techo `FD_SETSIZE` (1024) |
| **Compilación** | 🟢 Cumple | `-O2` sin `-g`; 0 warnings con gcc y clang en Linux y macOS |
| **Graceful shutdown** | 🟢 Cumple | 1ª SIGINT drena las conexiones activas, 2ª fuerza la salida; valgrind sin leaks |
| **RFC management** | 🟢 Cumple | `docs/mgmt-rfc.txt`, con `ACCESSLOG` incluido |
| **README** | 🟢 Cumple | Opciones y subcomandos de `mgmt-client` al día |
| **Informe** | 🟡 Parcial | Quedan secciones `_PENDIENTE_` (ver abajo) |
| **Sniffer POP3** | 🟡 Parcial | Parser implementado y testeado, pero no enganchado en `copy.c` (2ª entrega) |

---

## Riesgos que quedan para aprobar

### Riesgo 1 — Informe incompleto (bloquea la aprobación)
El docente dice: "no se puede corregir si falta el informe". En `docs/informe.md` quedan
marcadas `_PENDIENTE_`: §3 problemas encontrados (Partes A y D), §6 conclusiones, §7 datos de
las pruebas de stress y §11 diseño (Partes A/B). Para §7 hay números verificados en
`revision/02-devolucion.md` (500/500 conexiones y throughput antes y después), pero los scripts
de stress todavía no están en `test/`.

### Riesgo 2 — Sniffer POP3 sin enganchar (2ª entrega)
`src/socks5/pop3_sniffer.c` no se llama desde `copy.c`, así que no captura tráfico real. Falta
invocarlo en COPY cuando el destino es el puerto 110, respetando `-N` y `CONFIG SET sniffer`.

### Riesgos cerrados
Pipelining, REP de `ECONNREFUSED`, management sin conectar, access log con hora de compilación,
métricas stub, timeout de connect, copia con vuelta extra del select, SIGINT y el warning de clang.
Están todos resueltos y verificados (ver `revision/02-devolucion.md`).

---

## Archivos escritos en el repo

| Archivo | Acción | Agente |
|---------|--------|--------|
| `tpe_protos/docs/mgmt-rfc.txt` | Creado (RFC completo del protocolo de management; antes `rfc-monitoreo.txt`) | Agente 4 |
| `tpe_protos/docs/informe.md` | Creado (11 secciones, borrador) | Agente 3 |
| `tpe_protos/README.md` | Modificado (actualización de estado, opciones mgmt-client) | Agente 3 |

Verificado con `git status`: solo estos 3 archivos tocados.

---

## Archivos escritos en `tpe-revision/`

| Archivo | Contenido |
|---------|-----------|
| `revision/01-consigna.md` | Tabla RF1-RF8, RNF1-RNF9, condiciones de aprobación |
| `revision/02-devolucion.md` | Estado de las 12 observaciones del docente (todas resueltas) con commits y verificación |
| `estudio/guia-estudio.md` | Guía de coloquio: 11 temas teóricos con ubicación en código, justificación y preguntas |

---

## Items marcados como pendientes

### Informe (`docs/informe.md`, marcadas `_PENDIENTE_`)
- §3 — Problemas encontrados (Partes A y D)
- §6 — Conclusiones
- §7 — Datos de las pruebas de stress (y guardar los scripts en `test/`)
- §11 — Documento de diseño (Partes A/B)

### Código
- Enganchar el sniffer POP3 en `copy.c` (2ª entrega).
- Los 10 ítems de código de la devolución están resueltos; detalle en `revision/02-devolucion.md`.
