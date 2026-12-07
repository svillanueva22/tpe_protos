# tpe_protos — Proxy SOCKSv5

Trabajo Práctico Especial de **Protocolos de Comunicación 2026/2** (ITBA).

Servidor proxy **SOCKSv5** ([RFC 1928]) en C11, single-thread, con I/O no bloqueante
multiplexada, más un protocolo propio de monitoreo/configuración y su cliente.


## Dónde está cada cosa

| Material | Ubicación |
|----------|-----------|
| Enunciado | `docs/20262-r0.txt` |
| Guía para agentes de código y requisitos del TP | `AGENTS.md` |
| Plan del TP y reparto de partes | `docs/plan-tp.md` |
| Reparto de la Fase 0 | `docs/fase0-reparto.md` |
| Código de la cátedra (selector, buffer, parser, stm, …) | `src/lib/` |
| Utilidades de clase (logger, sockets bloqueantes del cliente) | `src/utils/` |
| Servidor `socks5d` | `src/server/`, `src/socks5/`, `src/mgmt/` |
| Cliente `mgmt-client` | `src-client/` |
| Informe | `docs/informe.md` |
| Protocolo de management (documento estilo RFC) | `docs/rfc-monitoreo.txt` |

## Dependencias

- `gcc` o `clang` con soporte de C11, y `make`.
- [Check](https://libcheck.github.io/check/) para los tests, y `pkg-config`:

```sh
# Debian / Ubuntu
sudo apt install build-essential check pkg-config

# macOS (Homebrew)
brew install check pkg-config
```

## Compilar

```sh
make            # compila socks5d y mgmt-client en la raíz del repo
make test       # compila y corre los tests unitarios (si uno falla, make falla)
make debug      # igual que make, pero con AddressSanitizer + UBSan
make clean      # borra build/ y los binarios
```

Los objetos van a `build/` (y a `build/debug/` con `make debug`).

Flags: `-std=c11 -Wall -Wextra -pedantic -g -D_POSIX_C_SOURCE=200112L -pthread`.
`_POSIX_C_SOURCE` hace falta porque `-std=c11` oculta `getaddrinfo`, `sigaction`, etc.

### Binarios

| Binario | Cómo se obtiene | Qué es |
|---------|-----------------|--------|
| `./socks5d` | `make` | Servidor SOCKSv5 + servidor de management |
| `./mgmt-client` | `make` | Cliente del protocolo de management |
| `./socks5d-debug`, `./mgmt-client-debug` | `make debug` | Versión con sanitizers |

Los binarios de `make debug` tienen otro nombre a propósito: **las pruebas de stress y de
rendimiento se hacen siempre con `./socks5d`** (sin sanitizers, que cambian memoria y fds).

## Ejecutar

```sh
./socks5d -u usuario:clave          # SOCKS en 0.0.0.0:1080, management en 127.0.0.1:8080
./mgmt-client -L 127.0.0.1 -P 8080  # cliente de management
```

Probar el servidor con `curl`:

```sh
curl -v --socks5-hostname usuario:clave@127.0.0.1:1080 http://example.com/
```

### Opciones de `socks5d`

| Opción | Significado | Default |
|--------|-------------|---------|
| `-h` | imprime la ayuda y termina | |
| `-v` | imprime la versión y termina | |
| `-l <addr>` | dirección donde escucha SOCKS | `0.0.0.0` |
| `-p <port>` | puerto SOCKS | `1080` |
| `-L <addr>` | dirección donde escucha management | `127.0.0.1` |
| `-P <port>` | puerto de management | `8080` |
| `-u <user>:<pass>` | usuario del proxy (se puede repetir, hasta 10) | |
| `-N` | deshabilita los disectores (sniffer de credenciales) | habilitados |

### Opciones de `mgmt-client`

| Opción | Significado | Default |
|--------|-------------|---------|
| `-h` | imprime la ayuda y termina | |
| `-v` | imprime la versión y termina | |
| `-L <addr>` | dirección del servidor de management | `127.0.0.1` |
| `-P <port>` | puerto del servidor de management | `8080` |
| `-u <usuario>` | usuario administrador para autenticación management (requerido) | |
| `-p <password>` | contraseña del administrador (requerido) | |

Si cambian las opciones, actualizar esta tabla y la de `AGENTS.md` §7.

## Notas

- El selector usa `select()`, así que el límite es `FD_SETSIZE` (1024 fds). Cada conexión
  SOCKS usa 2 fds; para muchas conexiones simultáneas subir el límite con `ulimit -n`.
- `SIGPIPE` se ignora en `main`; `MSG_NOSIGNAL` queda en `0` donde no existe (macOS).

## Créditos

Base de código de la cátedra (`src/lib/` y partes de `src/server/`, `src/socks5/`) de
Juan F. Codagnone — Protocolos de Comunicación, ITBA.

[RFC 1928]: https://www.rfc-editor.org/rfc/rfc1928
