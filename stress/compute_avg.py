#!/usr/bin/env python3
"""Calcula promedios por fila de los N runs de cada escenario."""
import csv, os, statistics, sys

RESULTS = os.path.join(os.path.dirname(__file__), "results")
N_RUNS = int(sys.argv[1]) if len(sys.argv) > 1 else 3

def load(scenario):
    runs = []
    for r in range(1, N_RUNS + 1):
        path = os.path.join(RESULTS, f"{scenario}_run{r}.csv")
        if os.path.exists(path):
            with open(path) as f:
                runs.append(list(csv.DictReader(f)))
    return runs

def avg_by_key(runs, key_cols, avg_cols):
    if not runs:
        return []
    keys = [tuple(row[k] for k in key_cols) for row in runs[0]]
    result = []
    for i, key in enumerate(keys):
        vals = {c: [] for c in avg_cols}
        for run in runs:
            if i < len(run):
                for c in avg_cols:
                    try:
                        vals[c].append(float(run[i][c]))
                    except (ValueError, KeyError):
                        pass
        row = dict(zip(key_cols, key))
        for c in avg_cols:
            row[c] = round(statistics.mean(vals[c]), 3) if vals[c] else '-'
        result.append(row)
    return result

# ── S1 ────────────────────────────────────────────────────────────────────────
print(f"\n=== S1: Máximas conexiones simultáneas  (promedio {N_RUNS} runs) ===")
print(f"{'N':>5}  {'OK':>5}  {'FAIL':>5}  {'OK%':>5}  {'handshake ms':>14}")
for row in avg_by_key(load('s1'), ['n'], ['success','failed','success_pct','handshake_ms_avg']):
    print(f"  {row['n']:>3}  {row['success']:>5}  {row['failed']:>5}  "
          f"{row['success_pct']:>4}%  {row['handshake_ms_avg']:>12} ms")

# ── S2 ────────────────────────────────────────────────────────────────────────
print(f"\n=== S2: Throughput  (promedio {N_RUNS} runs) ===")
print(f"{'N':>5}  {'MB/s total':>12}  {'KB/s/conn':>12}")
for row in avg_by_key(load('s2'), ['n'], ['throughput_mbps','per_conn_kbps']):
    print(f"  {row['n']:>3}  {row['throughput_mbps']:>10} MB/s  {row['per_conn_kbps']:>10} KB/s")

# ── S3 ────────────────────────────────────────────────────────────────────────
print(f"\n=== S3: Latencia P50/P90/P99  (promedio {N_RUNS} runs) ===")
print(f"{'N':>5}  {'P50 ms':>8}  {'P90 ms':>8}  {'P99 ms':>8}")
for row in avg_by_key(load('s3'), ['n'], ['p50_ms','p90_ms','p99_ms']):
    print(f"  {row['n']:>3}  {row['p50_ms']:>8}  {row['p90_ms']:>8}  {row['p99_ms']:>8}")

# ── S4 ────────────────────────────────────────────────────────────────────────
print(f"\n=== S4: Tasa de error  (promedio {N_RUNS} runs) ===")
print(f"{'max_conn':>9}  {'N':>5}  {'OK':>5}  {'error%':>7}")
for row in avg_by_key(load('s4'), ['max_connections','n'], ['success','error_pct']):
    print(f"  {row['max_connections']:>7}  {row['n']:>3}  {row['success']:>5}  {row['error_pct']:>6}%")

# ── S5 ────────────────────────────────────────────────────────────────────────
print(f"\n=== S5: idle_timeout  (promedio {N_RUNS} runs) ===")
print(f"{'timeout s':>10}  {'cerradas/50':>12}  {'tiempo cierre':>14}")
for row in avg_by_key(load('s5'), ['idle_timeout_s'], ['closed_by_server','avg_close_time_s']):
    print(f"  {row['idle_timeout_s']:>8}s  {row['closed_by_server']:>8} / 50  "
          f"{row['avg_close_time_s']:>12} s")
