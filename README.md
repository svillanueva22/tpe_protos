# tpe_protos — Proxy SOCKSv5

Trabajo Práctico Especial de **Protocolos de Comunicación 2026/2** (ITBA).

Servidor proxy **SOCKSv5** ([RFC 1928]) en C11, single-thread, con I/O no bloqueante
multiplexada (`select`), autenticación usuario/contraseña ([RFC 1929]), `CONNECT` a IPv4,
IPv6 y nombres de dominio, un protocolo propio de monitoreo/configuración y su cliente.

> **Estado:** el servidor SOCKS, el management, las métricas, el access log y los timeouts
> están implementados. El sniffer de credenciales POP3 (2ª entrega) todavía es un stub:
> `-N` y `CONFIG SET sniffer` existen, pero no capturan nada.

## Dónde está cada cosa

| Material | Ubicación |
|----------|-----------|
| Enunciado | `docs/20262-r0.txt` |
| Guía para agentes de código y requisitos del TP | `AGENTS.md` |
| Plan del TP y reparto de partes | `docs/plan-tp.md` |
| Reparto de la Fase 0 | `docs/fase0-reparto.md` |
| Protocolo de management (documento estilo RFC) | `docs/mgmt-rfc.txt` |
| Decisiones de diseño de la Parte C (access log, métricas, config, timeouts, …) | `docs/decisiones-parte-c.md` |
| Informe | _pendiente (se agrega en la entrega)_ |
| Código de la cátedra (selector, buffer, parser, stm, …) | `src/lib/` |
| Utilidades de clase (logger, sockets bloqueantes del cliente) | `src/utils/` |
| Servidor `socks5d` | `src/server/` (main, args, config, métricas, access log, usuarios), `src/socks5/` (máquina de estados de cada conexión), `src/mgmt/` (protocolo de management) |
| Cliente `mgmt-client` | `src-client/` |
| Tests | `test/` |

## Dependencias

- `gcc` o `clang` con soporte de C11, y `make`.
- [Check](https://libcheck.github.io/check/) para los tests, y `pkg-config`.
- Para `make smoke`: `bash`, `curl` y `python3`.

```sh
# Debian / Ubuntu
sudo apt install build-essential check pkg-config curl python3

# macOS (Homebrew)
brew install check pkg-config
```

## Compilar

```sh
make            # compila socks5d y mgmt-client en la raíz del repo
make test       # compila y corre los tests unitarios (si uno falla, make falla)
make smoke      # pruebas de humo contra un socks5d real: management y timeouts
make debug      # igual que make, pero con AddressSanitizer + UBSan
make clean      # borra build/ y los binarios
```

Los objetos van a `build/` (y a `build/debug/` con `make debug`).

Flags: `-std=c11 -Wall -Wextra -pedantic -g -D_POSIX_C_SOURCE=200112L -pthread`.
`_POSIX_C_SOURCE` hace falta porque `-std=c11` oculta `getaddrinfo`, `sigaction`, etc.

### Binarios

Quedan en la **raíz del repo**:

| Binario | Cómo se obtiene | Qué es |
|---------|-----------------|--------|
| `./socks5d` | `make` | Servidor SOCKSv5 + servidor de management |
| `./mgmt-client` | `make` | Cliente del protocolo de management |
| `./socks5d-debug`, `./mgmt-client-debug` | `make debug` | Versión con sanitizers |

Los binarios de `make debug` tienen otro nombre a propósito: **las pruebas de stress y de
rendimiento se hacen siempre con `./socks5d`** (sin sanitizers, que cambian memoria y fds).

## Ejecutar

```sh
./socks5d -u usuario:clave
```

Levanta SOCKS en `0.0.0.0:1080` y `[::]:1080`, y management en `127.0.0.1:8080`. Se termina
con `Ctrl-C` (`SIGINT`) o `SIGTERM`, que cierran todo de forma ordenada.

Probar el proxy con `curl`:

```sh
curl -v --socks5-hostname usuario:clave@127.0.0.1:1080 http://example.com/
```

### Opciones de `socks5d`

| Opción | Significado | Default |
|--------|-------------|---------|
| `-h` | imprime la ayuda y termina | |
| `-v` | imprime la versión y termina | |
| `-l <addr>` | dirección donde escucha SOCKS | `0.0.0.0` y `::` |
| `-p <port>` | puerto SOCKS | `1080` |
| `-L <addr>` | dirección donde escucha management | `127.0.0.1` |
| `-P <port>` | puerto de management | `8080` |
| `-a <user>:<pass>` | administrador de management | `admin:admin`, solo si management escucha en loopback |
| `-u <user>:<pass>` | usuario del proxy (se puede repetir, hasta 10) | |
| `-A <archivo>` | archivo del access log; si no se puede abrir, el servidor no arranca | `access.log` en el directorio actual |
| `-N` | deshabilita los disectores (sniffer de credenciales) | habilitados |

Si management escucha en una dirección que no es loopback, `-a` es obligatorio. Con el
administrador por defecto el servidor avisa en el log de arranque que conviene cambiarlo.

### Opciones de `mgmt-client`

```sh
./mgmt-client [-L addr] [-P port] -u usuario -p password <subcomando> [args...]
```

| Opción | Significado | Default |
|--------|-------------|---------|
| `-h` | imprime la ayuda y termina | |
| `-v` | imprime la versión y termina | |
| `-L <addr>` | dirección del servidor de management | `127.0.0.1` |
| `-P <port>` | puerto del servidor de management | `8080` |
| `-u <usuario>` | usuario administrador (requerido) | |
| `-p <password>` | password del administrador (requerida) | |

Subcomandos: `metrics`, `users list`, `users add <u> <p>`, `users del <u>`,
`users passwd <u> <p>`, `config get <clave>`, `config set <clave> <valor>`.

Ejemplos (con el servidor corriendo con el administrador por defecto):

```sh
./mgmt-client -u admin -p admin metrics
./mgmt-client -u admin -p admin users add pepe 1234
./mgmt-client -u admin -p admin config set idle_timeout 60
```

El protocolo (también se puede hablar a mano con `nc 127.0.0.1 8080`) está en
`docs/mgmt-rfc.txt`. Claves de `config`: `connect_timeout`, `idle_timeout`, `sniffer`,
`log_level`.

## Access log

`socks5d` escribe una línea por request en el archivo de `-A`, con fecha ISO-8601 en UTC,
pensada para `grep`:

```
2026-12-05T15:42:57Z event=request user=usuario client=192.0.2.7:51514 atyp=fqdn dest=example.com:80 ip=93.184.216.34 rep=0x00
2026-12-05T15:43:10Z event=auth_fail user=intruso client=192.0.2.7:51520
```

`atyp` es `ipv4`, `fqdn` o `ipv6` (lo que pidió el cliente), `dest` es el destino pedido, `ip`
es la dirección a la que realmente se conectó y `rep` el código de respuesta SOCKS.

```sh
grep 'dest=example.com' access.log       # ¿quién se conectó a example.com y cuándo?
grep 'event=auth_fail' access.log        # intentos de autenticación fallidos
```

Las líneas se escriben con buffer y se vuelcan una vez por vuelta del selector (decisión D1
en `docs/decisiones-parte-c.md`), así que el selector nunca se bloquea por el disco.

## Notas

- El selector usa `select()`, así que el límite es `FD_SETSIZE` (1024 fds). Cada conexión
  SOCKS usa 2 fds; el servidor acepta hasta 500 conexiones simultáneas. Para llegar ahí
  subir el límite con `ulimit -n 4096`.
- `connect_timeout` (10 s) e `idle_timeout` (300 s) se cambian en runtime por management.
  Un `connect()` que vence responde `REP 0x06`.
- `SIGPIPE` se ignora en `main`; `MSG_NOSIGNAL` queda en `0` donde no existe (macOS).

## Autores y licencia

**Grupo 14** — Protocolos de Comunicación 2026/2, ITBA:
Salvador Fernando Villanueva, Manuel Blacker, Beltran Lanusse y Santiago Fernandez Pacheco.

Licencia MIT (ver `LICENSE`).

## Créditos

Base de código de la cátedra (`src/lib/` y partes de `src/server/`, `src/socks5/`) de
Juan F. Codagnone — Protocolos de Comunicación, ITBA. Ese código no queda cubierto por la
licencia MIT del grupo.

[RFC 1928]: https://www.rfc-editor.org/rfc/rfc1928
[RFC 1929]: https://www.rfc-editor.org/rfc/rfc1929
