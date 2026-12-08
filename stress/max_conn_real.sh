#!/usr/bin/env bash
# Encuentra el límite real de conexiones simultáneas con max_connections=0.
set -uo pipefail

ROOT="/mnt/c/A_ITBA/protos_clases/tpe_protos"
PYTHON=python3
SOCKS_PORT=11080
MGMT_PORT=18080
ECHO_PORT=9000

SOCKS5D_PID=0
ECHO_PID=0
WORK=$(mktemp -d)

cleanup() {
    [ $SOCKS5D_PID -ne 0 ] && kill $SOCKS5D_PID 2>/dev/null || true
    [ $ECHO_PID -ne 0 ]    && kill $ECHO_PID    2>/dev/null || true
    rm -rf "$WORK"
}
trap cleanup EXIT

ulimit -n 4096
make -C "$ROOT" -s

"$ROOT/socks5d" -p "$SOCKS_PORT" -P "$MGMT_PORT" -u test:test \
    > "$WORK/server.log" 2>&1 &
SOCKS5D_PID=$!

"$PYTHON" "$ROOT/stress/echo_server.py" --port "$ECHO_PORT" \
    > "$WORK/echo.log" 2>&1 &
ECHO_PID=$!

for i in $(seq 1 60); do
    if "$PYTHON" -c "
import socket, sys
try:
    socket.create_connection(('127.0.0.1', $MGMT_PORT), timeout=0.5).close()
    sys.exit(0)
except OSError:
    sys.exit(1)" 2>/dev/null; then break; fi
    sleep 0.2
done
echo "Servidor listo."

# Deshabilitar max_connections e idle_timeout
"$PYTHON" - << PYEOF
import socket
s = socket.create_connection(('127.0.0.1', $MGMT_PORT), timeout=5)
f = s.makefile('rw', newline='\n')
f.readline()
f.write('AUTH admin admin\nCONFIG SET max_connections 0\nCONFIG SET idle_timeout 0\n')
f.flush()
print('AUTH:', f.readline().strip())
print('SET max_connections 0:', f.readline().strip())
print('SET idle_timeout 0:',    f.readline().strip())
s.close()
PYEOF

echo ""
echo "max_connections=0 (sin límite configurado)"
echo "Buscando límite real por FD_SETSIZE..."
echo ""

"$PYTHON" - "$SOCKS_PORT" "$ECHO_PORT" "$MGMT_PORT" << 'PYEOF'
import asyncio, socket, struct, sys, statistics, time

PROXY_PORT = int(sys.argv[1])
ECHO_PORT  = int(sys.argv[2])
MGMT_PORT  = int(sys.argv[3])

async def socks5_connect(reader, writer):
    u, p = b'test', b'test'
    writer.write(b'\x05\x01\x02'); await writer.drain()
    r = await asyncio.wait_for(reader.readexactly(2), 5.0)
    if r != b'\x05\x02': raise ConnectionError(r.hex())
    writer.write(b'\x01' + bytes([len(u)]) + u + bytes([len(p)]) + p); await writer.drain()
    r = await asyncio.wait_for(reader.readexactly(2), 5.0)
    if r[1] != 0: raise ConnectionError(r.hex())
    writer.write(b'\x05\x01\x00\x01' + socket.inet_aton('127.0.0.1') + struct.pack('!H', ECHO_PORT))
    await writer.drain()
    h = await asyncio.wait_for(reader.readexactly(4), 5.0)
    if h[1] != 0: raise ConnectionError(f'rep=0x{h[1]:02x}')
    await asyncio.wait_for(reader.readexactly(6), 5.0)  # IPv4 addr+port

def mgmt_metrics():
    s = socket.create_connection(('127.0.0.1', MGMT_PORT), timeout=5)
    f = s.makefile('rw', newline='\n')
    f.readline()
    f.write('AUTH admin admin\nMETRICS\n')
    f.flush()
    f.readline(); f.readline()
    m = {}
    for line in iter(f.readline, ''):
        line = line.strip()
        if line == '.': break
        k, _, v = line.partition('=')
        m[k] = v
    s.close()
    return m

async def trial(n):
    writers = []
    fail = 0
    async def try_one():
        nonlocal fail
        try:
            r, w = await asyncio.wait_for(
                asyncio.open_connection('127.0.0.1', PROXY_PORT), timeout=5.0)
            await socks5_connect(r, w)
            writers.append(w)
        except Exception:
            fail += 1
    tasks = [asyncio.create_task(try_one()) for _ in range(n)]
    await asyncio.gather(*tasks, return_exceptions=True)
    ok = len(writers)
    # Cerrar todo
    close_tasks = [asyncio.create_task(_close(w)) for w in writers]
    if close_tasks:
        await asyncio.gather(*close_tasks, return_exceptions=True)
    await asyncio.sleep(0.5)
    return ok, fail

async def _close(w):
    w.close()
    try: await asyncio.wait_for(w.wait_closed(), 1.0)
    except: pass

async def main():
    print(f"{'N':>5}  {'OK':>5}  {'FAIL':>5}  {'concurrentes (mgmt)':>22}")

    # Pasos grandes primero para confirmar que 500 pasa, luego fino cerca del límite
    coarse = list(range(490, 525, 2))
    fine   = list(range(505, 525, 1))
    ns = sorted(set(coarse + fine))

    prev_ok = None
    for n in ns:
        ok, fail = await trial(n)
        try:
            conc = mgmt_metrics().get('conexiones_concurrentes', '?')
        except Exception:
            conc = '?'
        marker = '  ← primer fallo' if fail > 0 and (prev_ok is None or prev_ok == n - 1) else ''
        print(f"  {n:>3}  {ok:>5}  {fail:>5}  {conc:>22}{marker}")
        if fail > 0 and prev_ok is None:
            prev_ok = ok
        if fail > n * 0.3:
            print(f"\nLímite real: {ok} conexiones simultáneas.")
            break

asyncio.run(main())
PYEOF
