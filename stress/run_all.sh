#!/usr/bin/env bash
# Ejecuta todos los escenarios de stress en secuencia.
#
# Uso:
#   # Desde la raíz del proyecto:
#   make
#   ./socks5d -p 1080 -P 8080 -u test:test &
#   SOCKS5D_PID=$!
#   python3 stress/echo_server.py &
#   ECHO_PID=$!
#   bash stress/run_all.sh
#   kill $SOCKS5D_PID $ECHO_PID
#
# O simplemente:
#   bash stress/run_all.sh --start-server
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
RESULTS="$SCRIPT_DIR/results"
PYTHON="${PYTHON:-python3}"
SOCKS5D="${SOCKS5D:-$ROOT/socks5d}"
SOCKS_PORT="${SOCKS_PORT:-1080}"
MGMT_PORT="${MGMT_PORT:-8080}"
ECHO_PORT="${ECHO_PORT:-9000}"
START_SERVER=0

SOCKS5D_PID=0
ECHO_PID=0

cleanup() {
    [ $SOCKS5D_PID -ne 0 ] && kill $SOCKS5D_PID 2>/dev/null || true
    [ $ECHO_PID -ne 0 ]    && kill $ECHO_PID    2>/dev/null || true
}
trap cleanup EXIT

for arg in "$@"; do
    [ "$arg" = "--start-server" ] && START_SERVER=1
done

mkdir -p "$RESULTS"

# ── Verificar dependencias ────────────────────────────────────────────────────

if ! command -v "$PYTHON" &>/dev/null; then
    echo "ERROR: python3 no encontrado" >&2; exit 1
fi

# ── Levantar servidor si se pidió ─────────────────────────────────────────────

if [ $START_SERVER -eq 1 ]; then
    if [ ! -x "$SOCKS5D" ]; then
        echo "Compilando socks5d..."
        make -C "$ROOT" -s
    fi
    echo "Iniciando socks5d en puerto $SOCKS_PORT..."
    "$SOCKS5D" -p "$SOCKS_PORT" -P "$MGMT_PORT" -u test:test \
        > "$RESULTS/socks5d.log" 2>&1 &
    SOCKS5D_PID=$!

    echo "Iniciando echo server en puerto $ECHO_PORT..."
    "$PYTHON" "$SCRIPT_DIR/echo_server.py" --port "$ECHO_PORT" \
        > "$RESULTS/echo_server.log" 2>&1 &
    ECHO_PID=$!

    # Esperar a que el servidor esté listo
    for i in $(seq 1 30); do
        if "$PYTHON" -c "
import socket, sys
try:
    socket.create_connection(('127.0.0.1', $MGMT_PORT), timeout=0.3).close()
    sys.exit(0)
except OSError:
    sys.exit(1)
" 2>/dev/null; then
            echo "Servidor listo."
            break
        fi
        sleep 0.2
        if [ $i -eq 30 ]; then
            echo "ERROR: el servidor no respondió en 6s" >&2; exit 1
        fi
    done
fi

# ── Función auxiliar para correr un escenario ─────────────────────────────────

run_scenario() {
    local name="$1"
    local out="$RESULTS/${name}.csv"
    echo ""
    echo "════════════════════════════════════════"
    echo " Escenario $name"
    echo "════════════════════════════════════════"
    "$PYTHON" "$SCRIPT_DIR/stress_test.py" \
        --scenario "$name" \
        --proxy-port "$SOCKS_PORT" \
        --echo-port  "$ECHO_PORT" \
        --mgmt-port  "$MGMT_PORT" \
        -o "$out"
}

# ── Ejecutar todos los escenarios ─────────────────────────────────────────────

run_scenario s1
run_scenario s2
run_scenario s3
run_scenario s4
run_scenario s5

echo ""
echo "════════════════════════════════════════"
echo " Resultados guardados en $RESULTS/"
ls -lh "$RESULTS/"*.csv 2>/dev/null || true
echo "════════════════════════════════════════"
