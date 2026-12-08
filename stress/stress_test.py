#!/usr/bin/env python3
"""
Pruebas de stress para socks5d.

Escenarios:
  s1  Máximas conexiones simultáneas
  s2  Degradación del throughput (bytes/s vs N conexiones)
  s3  Latencia P50/P90/P99 por nivel de concurrencia
  s4  Tasa de error y rechazos al superar max_connections
  s5  Efecto de idle_timeout en recuperación de recursos

Prerequisitos:
    ./socks5d -p 1080 -P 8080 -u test:test &
    python3 stress/echo_server.py &

Uso:
    python3 stress/stress_test.py --scenario s1
    python3 stress/stress_test.py --scenario s2 -o stress/results/s2.csv
    python3 stress/stress_test.py --scenario s3 -o stress/results/s3.csv
    python3 stress/stress_test.py --scenario s4 -o stress/results/s4.csv
    python3 stress/stress_test.py --scenario s5 -o stress/results/s5.csv

Nota: en Linux puede ser necesario aumentar el límite de FDs antes de s1/s4:
    ulimit -n 4096
"""

import argparse
import asyncio
import csv
import socket
import statistics
import struct
import sys
import time

# ── Configuración por defecto ─────────────────────────────────────────────────

PROXY_HOST = '127.0.0.1'
PROXY_PORT = 1080
ECHO_HOST  = '127.0.0.1'
ECHO_PORT  = 9000
MGMT_PORT  = 8080
SOCKS_USER = 'test'
SOCKS_PASS = 'test'
MGMT_USER  = 'admin'
MGMT_PASS  = 'admin'

# ── Helpers SOCKS5 ────────────────────────────────────────────────────────────

async def _read_exactly(reader, n, timeout=5.0):
    return await asyncio.wait_for(reader.readexactly(n), timeout=timeout)


async def socks5_connect(reader, writer, dest_host, dest_port, user, password):
    """
    Realiza el handshake completo SOCKS5 (hello + auth + CONNECT).
    Devuelve la duración del handshake en segundos.
    Lanza ConnectionError si el servidor rechaza en algún paso.
    """
    t0 = time.perf_counter()
    user_b, pass_b = user.encode(), password.encode()

    # -- Negociación de método (RFC 1928 §3) --
    writer.write(b'\x05\x01\x02')
    await writer.drain()
    resp = await _read_exactly(reader, 2)
    if resp != b'\x05\x02':
        raise ConnectionError(f'método rechazado: {resp.hex()}')

    # -- Autenticación usuario/contraseña (RFC 1929) --
    writer.write(b'\x01' + bytes([len(user_b)]) + user_b +
                              bytes([len(pass_b)]) + pass_b)
    await writer.drain()
    resp = await _read_exactly(reader, 2)
    if resp[1] != 0:
        raise ConnectionError(f'auth fallida: {resp.hex()}')

    # -- CONNECT request (destino IPv4) --
    packed = socket.inet_aton(dest_host)
    writer.write(b'\x05\x01\x00\x01' + packed + struct.pack('!H', dest_port))
    await writer.drain()

    # -- Respuesta CONNECT: VER REP RSV ATYP + dirección de binding --
    hdr = await _read_exactly(reader, 4)
    if hdr[1] != 0:
        raise ConnectionError(f'CONNECT rechazado rep=0x{hdr[1]:02x}')
    atyp = hdr[3]
    if atyp == 1:    # IPv4
        await _read_exactly(reader, 6)       # addr(4) + port(2)
    elif atyp == 3:  # dominio
        n = (await _read_exactly(reader, 1))[0]
        await _read_exactly(reader, n + 2)
    elif atyp == 4:  # IPv6
        await _read_exactly(reader, 18)      # addr(16) + port(2)

    return time.perf_counter() - t0


async def open_socks5(dest_host=None, dest_port=None):
    """
    Abre conexión TCP al proxy y completa el handshake SOCKS5.
    Devuelve (reader, writer, latencia_handshake_en_segundos).
    """
    dest_host = dest_host or ECHO_HOST
    dest_port = dest_port or ECHO_PORT
    reader, writer = await asyncio.wait_for(
        asyncio.open_connection(PROXY_HOST, PROXY_PORT), timeout=5.0
    )
    lat = await socks5_connect(reader, writer, dest_host, dest_port, SOCKS_USER, SOCKS_PASS)
    return reader, writer, lat


async def close_writer(writer):
    writer.close()
    try:
        await asyncio.wait_for(writer.wait_closed(), timeout=1.0)
    except Exception:
        pass

# ── Helpers management protocol ───────────────────────────────────────────────

def mgmt_metrics():
    """Devuelve el dict de métricas actuales del servidor."""
    s = socket.create_connection(('127.0.0.1', MGMT_PORT), timeout=5)
    f = s.makefile('rw', newline='\n')
    f.readline()  # banner
    f.write(f'AUTH {MGMT_USER} {MGMT_PASS}\nMETRICS\n')
    f.flush()
    f.readline()  # AUTH OK
    f.readline()  # METRICS OK
    metrics = {}
    for line in iter(f.readline, ''):
        line = line.strip()
        if line == '.':
            break
        k, _, v = line.partition('=')
        metrics[k] = v
    s.close()
    return metrics


def mgmt_set(key, value):
    """Ejecuta CONFIG SET key value via protocolo de management."""
    s = socket.create_connection(('127.0.0.1', MGMT_PORT), timeout=5)
    f = s.makefile('rw', newline='\n')
    f.readline()
    f.write(f'AUTH {MGMT_USER} {MGMT_PASS}\nCONFIG SET {key} {value}\n')
    f.flush()
    f.readline()  # AUTH OK
    resp = f.readline().strip()
    s.close()
    return resp


# ── Salida CSV ────────────────────────────────────────────────────────────────

def write_csv(output_path, fieldnames, rows):
    if output_path:
        f = open(output_path, 'w', newline='')
    else:
        f = sys.stdout
    w = csv.DictWriter(f, fieldnames=fieldnames)
    w.writeheader()
    w.writerows(rows)
    if output_path:
        f.close()
        print(f'# Resultados guardados en {output_path}')


# ── S1: Máximas conexiones simultáneas ───────────────────────────────────────

async def scenario_s1(output):
    """
    Abre N conexiones que completan el handshake SOCKS5 y se quedan abiertas.
    Incrementa N hasta que el servidor empieza a rechazar.
    """
    print('# S1: Máximas conexiones simultáneas')
    print('# Configurando idle_timeout=0 para evitar cierres durante la prueba...')
    mgmt_set('idle_timeout', '0')
    await asyncio.sleep(0.3)

    rows = []
    n_values = list(range(10, 510, 10)) + [510, 520, 550, 600]

    for n in n_values:
        writers_held = []
        latencies = []
        fail_count = 0

        async def try_connect():
            nonlocal fail_count
            try:
                r, w, lat = await open_socks5()
                # Guardamos el writer; la conexión queda abierta hasta que lo cerremos
                latencies.append(lat * 1000)
                writers_held.append(w)
            except Exception:
                fail_count += 1

        tasks = [asyncio.create_task(try_connect()) for _ in range(n)]
        await asyncio.gather(*tasks, return_exceptions=True)

        success = len(writers_held)

        # Cerrar todas las conexiones exitosas
        close_tasks = [asyncio.create_task(close_writer(w)) for w in writers_held]
        if close_tasks:
            await asyncio.gather(*close_tasks, return_exceptions=True)
        await asyncio.sleep(0.5)  # dar tiempo al proxy para liberar los FDs

        avg = statistics.mean(latencies) if latencies else 0.0
        pct = 100 * success / n if n else 0
        row = {
            'n': n,
            'success': success,
            'failed': fail_count,
            'success_pct': round(pct, 1),
            'handshake_ms_avg': round(avg, 2),
        }
        rows.append(row)
        print(f'  N={n:4d}:  OK={success:4d}  FAIL={fail_count:4d}  ({pct:.0f}%)  '
              f'handshake_avg={avg:.1f}ms')

        if fail_count > n * 0.5:
            print(f'# Más del 50% de rechazos en N={n}. Límite encontrado.')
            break

    write_csv(output, ['n', 'success', 'failed', 'success_pct', 'handshake_ms_avg'], rows)
    print('# Restaurando idle_timeout=300...')
    mgmt_set('idle_timeout', '300')


# ── S2: Degradación del throughput ───────────────────────────────────────────

async def scenario_s2(output, duration=10):
    """
    N conexiones simultáneas transfieren datos en loop durante `duration` segundos.
    Mide throughput agregado y por conexión.
    """
    print(f'# S2: Degradación del throughput  (ventana={duration}s por nivel)')
    rows = []
    n_values = [1, 5, 10, 25, 50, 100, 200, 300, 400, 500]
    chunk = b'A' * 4096

    for n in n_values:
        total_bytes = 0
        lock = asyncio.Lock()
        loop = asyncio.get_running_loop()
        end_at = loop.time() + duration

        async def run_one():
            nonlocal total_bytes
            sent = 0
            try:
                r, w, _ = await open_socks5()
                while asyncio.get_running_loop().time() < end_at:
                    w.write(chunk)
                    await w.drain()
                    data = await asyncio.wait_for(r.read(4096), timeout=15.0)
                    if not data:
                        break
                    sent += len(data)
                await close_writer(w)
            except Exception:
                pass
            async with lock:
                total_bytes += sent

        tasks = [asyncio.create_task(run_one()) for _ in range(n)]
        await asyncio.gather(*tasks, return_exceptions=True)
        await asyncio.sleep(0.5)

        mbps = total_bytes / duration / 1e6
        per_conn_kbps = (total_bytes / duration / 1e3) / n if n else 0
        row = {
            'n': n,
            'throughput_mbps': round(mbps, 3),
            'per_conn_kbps': round(per_conn_kbps, 2),
            'total_bytes': total_bytes,
        }
        rows.append(row)
        print(f'  N={n:4d}:  {mbps:.3f} MB/s total  |  {per_conn_kbps:.1f} KB/s por conexión')

    write_csv(output, ['n', 'throughput_mbps', 'per_conn_kbps', 'total_bytes'], rows)


# ── S3: Latencia P50/P90/P99 ─────────────────────────────────────────────────

async def scenario_s3(output, requests_per_worker=100):
    """
    N workers concurrentes, cada uno realiza `requests_per_worker` ciclos completos
    (conexión → handshake SOCKS5 → enviar 64B → recibir 64B → cerrar).
    Mide latencia de extremo a extremo.
    """
    print(f'# S3: Latencia P50/P90/P99  ({requests_per_worker} requests por worker)')
    rows = []
    n_values = [1, 10, 50, 100, 200, 400]

    for n in n_values:
        all_lats = []
        lock = asyncio.Lock()
        payload = b'X' * 64

        async def worker():
            lats = []
            for _ in range(requests_per_worker):
                t0 = time.perf_counter()
                try:
                    r, w, _ = await open_socks5()
                    w.write(payload)
                    await w.drain()
                    await _read_exactly(r, len(payload))
                    await close_writer(w)
                    lats.append((time.perf_counter() - t0) * 1000)
                except Exception:
                    pass
            async with lock:
                all_lats.extend(lats)

        tasks = [asyncio.create_task(worker()) for _ in range(n)]
        await asyncio.gather(*tasks, return_exceptions=True)
        await asyncio.sleep(0.3)

        total = len(all_lats)
        if total:
            s = sorted(all_lats)
            p50 = s[int(total * 0.50)]
            p90 = s[int(total * 0.90)]
            p99 = s[min(int(total * 0.99), total - 1)]
        else:
            p50 = p90 = p99 = 0.0

        row = {
            'n': n,
            'requests_ok': total,
            'p50_ms': round(p50, 2),
            'p90_ms': round(p90, 2),
            'p99_ms': round(p99, 2),
        }
        rows.append(row)
        print(f'  N={n:4d}:  P50={p50:.2f}ms  P90={p90:.2f}ms  P99={p99:.2f}ms  '
              f'(n={total} mediciones)')

    write_csv(output, ['n', 'requests_ok', 'p50_ms', 'p90_ms', 'p99_ms'], rows)


# ── S4: Tasa de error y rechazos ─────────────────────────────────────────────

async def scenario_s4(output):
    """
    Intenta establecer N conexiones simultáneas donde N > max_connections.
    Mide cuántas son rechazadas y de qué forma.
    """
    print('# S4: Tasa de error y rechazos al superar max_connections')
    rows = []

    # Prueba con max_connections bajo (50) para comportamiento controlado
    for max_conns, test_ns in [
        (50,  [40, 50, 55, 60, 75, 100]),
        (500, [480, 500, 510, 600, 800]),
    ]:
        print(f'\n## max_connections={max_conns}')
        mgmt_set('max_connections', str(max_conns))
        await asyncio.sleep(0.5)

        for n in test_ns:
            ok = 0
            refused = 0   # TCP RST / ConnectionRefusedError
            timed_out = 0
            proto_err = 0  # aceptado por TCP pero rechazado a nivel SOCKS5

            async def try_one():
                nonlocal ok, refused, timed_out, proto_err
                try:
                    r, w, _ = await open_socks5()
                    ok += 1
                    await close_writer(w)
                except ConnectionRefusedError:
                    refused += 1
                except asyncio.TimeoutError:
                    timed_out += 1
                except ConnectionError:
                    # Incluye rechazos en el handshake SOCKS5 (rep != 0x00)
                    proto_err += 1
                except OSError:
                    refused += 1

            tasks = [asyncio.create_task(try_one()) for _ in range(n)]
            await asyncio.gather(*tasks, return_exceptions=True)
            await asyncio.sleep(0.5)

            error_pct = round(100 * (n - ok) / n, 1) if n else 0
            row = {
                'max_connections': max_conns,
                'n': n,
                'success': ok,
                'tcp_refused': refused,
                'proto_rejected': proto_err,
                'timeout': timed_out,
                'error_pct': error_pct,
            }
            rows.append(row)
            print(f'  N={n:4d}:  OK={ok}  RST={refused}  SOCKS_ERR={proto_err}  '
                  f'timeout={timed_out}  ({error_pct:.0f}% error)')

    # Restaurar
    mgmt_set('max_connections', '500')
    write_csv(output,
              ['max_connections', 'n', 'success', 'tcp_refused', 'proto_rejected',
               'timeout', 'error_pct'],
              rows)


# ── S5: Efecto de idle_timeout ────────────────────────────────────────────────

async def scenario_s5(output):
    """
    Abre N_CONNS conexiones que completan el handshake SOCKS5 y luego no envían
    datos (modo idle). Mide cuándo y si el servidor las cierra según idle_timeout.
    """
    print('# S5: Efecto de idle_timeout en recuperación de recursos')
    N_CONNS = 50
    rows = []

    for idle_s in [0, 10, 30]:
        label = 'deshabilitado' if idle_s == 0 else f'{idle_s}s'
        print(f'\n## idle_timeout={idle_s}  ({label})')
        mgmt_set('idle_timeout', str(idle_s))
        await asyncio.sleep(0.5)

        close_times = []
        lock = asyncio.Lock()
        t_start = time.monotonic()

        # Tiempo máximo de espera: 2× el timeout + margen, o 15s si deshabilitado
        max_wait = (idle_s * 2 + 8) if idle_s > 0 else 15.0

        async def hold_idle():
            try:
                r, w, _ = await open_socks5()
                server_closed = False
                try:
                    # r.read(1) devuelve b'' cuando el servidor cierra (EOF)
                    data = await asyncio.wait_for(r.read(1), timeout=float(max_wait))
                    server_closed = (data == b'')
                except asyncio.TimeoutError:
                    pass
                if server_closed:
                    async with lock:
                        close_times.append(time.monotonic() - t_start)
                await close_writer(w)
            except Exception:
                pass

        tasks = [asyncio.create_task(hold_idle()) for _ in range(N_CONNS)]

        # Muestrear métricas mientras esperamos
        snapshots = []
        poll_end = time.monotonic() + max_wait + 1
        while time.monotonic() < poll_end:
            try:
                m = mgmt_metrics()
                snapshots.append({
                    'elapsed_s': round(time.monotonic() - t_start, 1),
                    'conexiones_concurrentes': m.get('conexiones_concurrentes', '?'),
                })
            except Exception:
                pass
            await asyncio.sleep(2)

        await asyncio.gather(*tasks, return_exceptions=True)

        closed = len(close_times)
        avg_t = statistics.mean(close_times) if close_times else 0.0

        print(f'  Conexiones cerradas por el servidor: {closed}/{N_CONNS}')
        if close_times:
            print(f'  Tiempo promedio hasta cierre: {avg_t:.1f}s')
        print('  Snapshots de conexiones_concurrentes:')
        for snap in snapshots:
            print(f'    t={snap["elapsed_s"]:5.1f}s → '
                  f'{snap["conexiones_concurrentes"]} conexiones activas')

        rows.append({
            'idle_timeout_s': idle_s,
            'n_opened': N_CONNS,
            'closed_by_server': closed,
            'avg_close_time_s': round(avg_t, 2),
        })

    # Restaurar
    mgmt_set('idle_timeout', '300')
    write_csv(output,
              ['idle_timeout_s', 'n_opened', 'closed_by_server', 'avg_close_time_s'],
              rows)


# ── Main ──────────────────────────────────────────────────────────────────────

SCENARIOS = {
    's1': scenario_s1,
    's2': scenario_s2,
    's3': scenario_s3,
    's4': scenario_s4,
    's5': scenario_s5,
}


def parse_args():
    p = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    p.add_argument('--scenario', choices=list(SCENARIOS), required=True,
                   help='Escenario a ejecutar')
    p.add_argument('-o', '--output', default=None,
                   help='Archivo CSV de salida (default: stdout)')
    p.add_argument('--proxy-port', type=int, default=PROXY_PORT)
    p.add_argument('--echo-port',  type=int, default=ECHO_PORT)
    p.add_argument('--mgmt-port',  type=int, default=MGMT_PORT)
    p.add_argument('--user',       default=SOCKS_USER)
    p.add_argument('--password',   default=SOCKS_PASS)
    p.add_argument('--admin',      default=MGMT_USER)
    p.add_argument('--admin-pass', default=MGMT_PASS)
    return p.parse_args()


def main():
    args = parse_args()

    global PROXY_PORT, ECHO_PORT, MGMT_PORT, SOCKS_USER, SOCKS_PASS, MGMT_USER, MGMT_PASS
    PROXY_PORT = args.proxy_port
    ECHO_PORT  = args.echo_port
    MGMT_PORT  = args.mgmt_port
    SOCKS_USER = args.user
    SOCKS_PASS = args.password
    MGMT_USER  = args.admin
    MGMT_PASS  = args.admin_pass

    fn = SCENARIOS[args.scenario]
    # Todos los escenarios aceptan `output` como primer argumento
    asyncio.run(fn(args.output))


if __name__ == '__main__':
    main()
