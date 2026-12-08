#!/usr/bin/env bash
# Corre los 5 escenarios N veces y calcula promedios.
# Uso: bash run_multi.sh [N_runs]  (default 2)
set -uo pipefail

ROOT="/mnt/c/A_ITBA/protos_clases/tpe_protos"
RESULTS="$ROOT/stress/results"
PYTHON=python3
SOCKS_PORT=11080
MGMT_PORT=18080
ECHO_PORT=9000
N_RUNS="${1:-2}"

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

# ── Guardar run anterior como run1 si existe y no hay run1 todavía ─────────
for s in s1 s2 s3 s4 s5; do
    src="$RESULTS/${s}.csv"
    dst="$RESULTS/${s}_run1.csv"
    if [ -f "$src" ] && [ ! -f "$dst" ]; then
        cp "$src" "$dst"
        echo "Guardado run anterior: ${s}_run1.csv"
    fi
done

# ── Levantar servidor ─────────────────────────────────────────────────────
echo ""
echo "[$(date +%T)] Compilando..."
make -C "$ROOT" -s

echo "[$(date +%T)] Iniciando socks5d..."
"$ROOT/socks5d" -p "$SOCKS_PORT" -P "$MGMT_PORT" -u test:test \
    > "$WORK/server.log" 2>&1 &
SOCKS5D_PID=$!

echo "[$(date +%T)] Iniciando echo server..."
"$PYTHON" "$ROOT/stress/echo_server.py" --port "$ECHO_PORT" \
    > "$WORK/echo.log" 2>&1 &
ECHO_PID=$!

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
        echo "ERROR: servidor no respondió" >&2
        cat "$WORK/server.log" >&2
        exit 1
    fi
done

ARGS="--proxy-port $SOCKS_PORT --mgmt-port $MGMT_PORT --echo-port $ECHO_PORT"

# ── Correr N_RUNS veces (empezando desde run2 si ya existe run1) ──────────
START_RUN=2
for s in s1 s2 s3 s4 s5; do
    if [ ! -f "$RESULTS/${s}_run1.csv" ]; then
        START_RUN=1
    fi
done

END_RUN=$(( START_RUN + N_RUNS - 1 ))

for run in $(seq "$START_RUN" "$END_RUN"); do
    echo ""
    echo "╔══════════════════════════════════════════╗"
    echo "║  RUN $run / $END_RUN  — $(date +%T)                   ║"
    echo "╚══════════════════════════════════════════╝"
    for scenario in s1 s2 s3 s4 s5; do
        echo ""
        echo "  ── Escenario $scenario (run $run) ──"
        "$PYTHON" "$ROOT/stress/stress_test.py" \
            --scenario "$scenario" $ARGS \
            -o "$RESULTS/${scenario}_run${run}.csv" 2>&1
        echo "  [$(date +%T)] $scenario run$run OK"
    done
done

# ── Calcular promedios ────────────────────────────────────────────────────
echo ""
echo "╔══════════════════════════════════════════╗"
echo "║  CALCULANDO PROMEDIOS                    ║"
echo "╚══════════════════════════════════════════╝"

"$PYTHON" - "$RESULTS" "$END_RUN" << 'PYEOF'
import csv, sys, statistics, os

results_dir = sys.argv[1]
total_runs  = int(sys.argv[2])

def load_runs(scenario, n_runs):
    rows_by_key = {}
    for run in range(1, n_runs + 1):
        path = os.path.join(results_dir, f"{scenario}_run{run}.csv")
        if not os.path.exists(path):
            continue
        with open(path) as f:
            for row in csv.DictReader(f):
                # Clave = valores de los campos no numéricos (identificadores de fila)
                key = tuple(sorted((k, v) for k, v in row.items()
                                   if not _is_float(v)))
                rows_by_key.setdefault(key, []).append(row)
    return rows_by_key

def _is_float(v):
    try: float(v); return True
    except (ValueError, TypeError): return False

def avg_rows(rows_by_key):
    averaged = []
    for key, rows in sorted(rows_by_key.items()):
        if not rows: continue
        all_keys = list(rows[0].keys())
        result = {}
        for k in all_keys:
            vals = [float(r[k]) for r in rows if _is_float(r[k])]
            if vals:
                result[k] = round(statistics.mean(vals), 3)
            else:
                result[k] = rows[0][k]
        averaged.append(result)
    return averaged

scenarios = {
    's1': ('S1 — Máximas conexiones simultáneas', ['n','success','failed','success_pct','handshake_ms_avg']),
    's2': ('S2 — Throughput vs N conexiones',      ['n','throughput_mbps','per_conn_kbps','total_bytes']),
    's3': ('S3 — Latencia P50/P90/P99',            ['n','requests_ok','p50_ms','p90_ms','p99_ms']),
    's4': ('S4 — Tasa de error',                   ['max_connections','n','success','tcp_refused','proto_rejected','timeout','error_pct']),
    's5': ('S5 — idle_timeout',                    ['idle_timeout_s','n_opened','closed_by_server','avg_close_time_s']),
}

for sc, (title, fields) in scenarios.items():
    print(f"\n{'='*60}")
    print(f"  {title}  (promedio de {total_runs} runs)")
    print('='*60)
    rows_by_key = load_runs(sc, total_runs)
    averaged = avg_rows(rows_by_key)
    if not averaged:
        print("  (sin datos)")
        continue

    # Encabezado
    header = "  " + "  ".join(f"{f:>18}" for f in fields)
    print(header)
    print("  " + "-" * (20 * len(fields)))
    for row in averaged:
        line = "  " + "  ".join(f"{str(row.get(f, '-')):>18}" for f in fields)
        print(line)

    # Guardar CSV promedio
    out_path = os.path.join(results_dir, f"{sc}_avg.csv")
    with open(out_path, 'w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        w.writerows(averaged)
    print(f"  → {out_path}")

PYEOF

echo ""
echo "[$(date +%T)] Listo. CSVs de promedio guardados en $RESULTS/"
