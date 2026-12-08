#!/usr/bin/env bash
set -uo pipefail

ROOT="/mnt/c/A_ITBA/protos_clases/tpe_protos"
RESULTS="$ROOT/stress/results"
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

mkdir -p "$RESULTS"
ulimit -n 4096

echo "[$(date +%T)] Compilando..."
make -C "$ROOT" -s

echo "[$(date +%T)] Iniciando socks5d (puerto $SOCKS_PORT)..."
"$ROOT/socks5d" -p "$SOCKS_PORT" -P "$MGMT_PORT" -u test:test \
    > "$WORK/server.log" 2>&1 &
SOCKS5D_PID=$!

echo "[$(date +%T)] Iniciando echo server (puerto $ECHO_PORT)..."
"$PYTHON" "$ROOT/stress/echo_server.py" --port "$ECHO_PORT" \
    > "$WORK/echo.log" 2>&1 &
ECHO_PID=$!

# Esperar a que el mgmt port responda
echo "[$(date +%T)] Esperando servidor..."
for i in $(seq 1 80); do
    if "$PYTHON" -c "
import socket, sys
try:
    socket.create_connection(('127.0.0.1', $MGMT_PORT), timeout=0.5).close()
    sys.exit(0)
except OSError:
    sys.exit(1)" 2>/dev/null; then
        echo "[$(date +%T)] Servidor listo (intento $i)."
        break
    fi
    sleep 0.2
    if [ "$i" -eq 80 ]; then
        echo "ERROR: servidor no respondió tras 16s" >&2
        echo "--- server.log ---" >&2
        cat "$WORK/server.log" >&2
        exit 1
    fi
done

ARGS="--proxy-port $SOCKS_PORT --mgmt-port $MGMT_PORT --echo-port $ECHO_PORT"

for scenario in s1 s2 s3 s4 s5; do
    echo ""
    echo "════════════════════════════════════════"
    echo "[$(date +%T)] Escenario $scenario"
    echo "════════════════════════════════════════"
    "$PYTHON" "$ROOT/stress/stress_test.py" \
        --scenario "$scenario" $ARGS \
        -o "$RESULTS/${scenario}.csv" 2>&1
    EC=$?
    echo "[$(date +%T)] $scenario terminado (exit=$EC)."
done

echo ""
echo "[$(date +%T)] Todos los escenarios completados."
ls -lh "$RESULTS/"*.csv 2>/dev/null
