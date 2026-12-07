#!/usr/bin/env python3
"""
Prueba de stress de socks5d: conexiones concurrentes maximas y degradacion del
throughput a medida que crecen (AGENTS.md SS9, requerimiento 1 y 3 del enunciado).

    make && python3 test/stress_test.py                # SOCKS5D=./socks5d-debug NO vale
                                                         # para estos numeros (AGENTS.md SS9:
                                                         # los sanitizers cambian memoria y fds)

Levanta su propio socks5d (en un directorio temporal) y un servidor de eco TCP local.
Para cada nivel de concurrencia en LEVELS abre N conexiones SOCKS5 (CONNECT al eco) en
paralelo -- un thread por conexion del lado del cliente -- hace eco continuo durante
DURATION segundos y mide cuantas lograron autenticarse y conectar, y el throughput
agregado y por conexion. Imprime una tabla Markdown y la vuelca a test/stress_results.md.

Variables de entorno: STRESS_LEVELS ("10,50,...") y STRESS_DURATION (segundos, float).
"""
import collections
import os
import resource
import selectors
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOCKS5D = os.path.abspath(os.environ.get("SOCKS5D", os.path.join(ROOT, "socks5d")))
SOCKS_PORT = int(os.environ.get("SOCKS_PORT", "21091"))
MGMT_PORT = int(os.environ.get("MGMT_PORT", "28091"))
ECHO_PORT = int(os.environ.get("ECHO_PORT", "0"))  # 0 = el SO elige uno libre

PROXY_USER = b"stress"
PROXY_PASS = b"stress"
PAYLOAD = os.urandom(32 * 1024)  # 32 KiB por ida y vuelta de eco
DURATION = float(os.environ.get("STRESS_DURATION", "3"))
LEVELS = [int(x) for x in os.environ.get(
    "STRESS_LEVELS", "10,50,100,200,300,400,500,520,560,600").split(",")]

RESULTS_MD = os.path.join(ROOT, "test", "stress_results.md")


# ---------------------------------------------------------------- servidor de eco ----

class EchoServer:
    """Eco TCP simple: un thread por conexion aceptada. Solo para esta prueba."""

    def __init__(self, port):
        self.lsock = socket.socket()
        self.lsock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.lsock.bind(("127.0.0.1", port))
        self.lsock.listen(1024)
        self.port = self.lsock.getsockname()[1]
        self._stop = False
        self._threads = []
        self._accept_thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._accept_thread.start()

    def _accept_loop(self):
        self.lsock.settimeout(0.5)
        while not self._stop:
            try:
                conn, _ = self.lsock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            t = threading.Thread(target=self._echo, args=(conn,), daemon=True)
            t.start()
            self._threads.append(t)

    @staticmethod
    def _echo(conn):
        try:
            conn.settimeout(DURATION + 15)
            while True:
                data = conn.recv(65536)
                if not data:
                    break
                conn.sendall(data)
        except OSError:
            pass
        finally:
            conn.close()

    def stop(self):
        self._stop = True
        self.lsock.close()


# ---------------------------------------------------------------- cliente SOCKS ----

def recv_exact(sock, n):
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        if not chunk:
            raise EOFError("conexion cerrada (%d/%d bytes)" % (len(data), n))
        data += chunk
    return data


def worker(idx, echo_port, results):
    t0 = time.perf_counter()
    s = None
    try:
        s = socket.create_connection(("127.0.0.1", SOCKS_PORT), timeout=10)
        s.settimeout(10)
        s.sendall(b"\x05\x01\x02")
        if recv_exact(s, 2) != b"\x05\x02":
            raise RuntimeError("metodo de auth rechazado")
        s.sendall(b"\x01" + bytes([len(PROXY_USER)]) + PROXY_USER
                  + bytes([len(PROXY_PASS)]) + PROXY_PASS)
        if recv_exact(s, 2) != b"\x01\x00":
            raise RuntimeError("auth rechazada")
        s.sendall(b"\x05\x01\x00\x01" + socket.inet_aton("127.0.0.1")
                  + echo_port.to_bytes(2, "big"))
        reply = recv_exact(s, 10)
        rep = reply[1]
        latency = time.perf_counter() - t0
        if rep != 0:
            results[idx] = dict(ok=False, bytes=0, latency=latency, err="rep=0x%02x" % rep)
            return

        s.settimeout(DURATION + 15)
        total = 0
        end = time.monotonic() + DURATION
        while time.monotonic() < end:
            s.sendall(PAYLOAD)
            recv_exact(s, len(PAYLOAD))
            total += len(PAYLOAD) * 2
        results[idx] = dict(ok=True, bytes=total, latency=latency, err=None)
    except Exception as e:
        results[idx] = dict(ok=False, bytes=0, latency=time.perf_counter() - t0, err=repr(e))
    finally:
        if s is not None:
            try:
                s.close()
            except OSError:
                pass


def run_level(n, echo_port):
    results = [None] * n
    threads = [threading.Thread(target=worker, args=(i, echo_port, results)) for i in range(n)]

    peak = [0]
    stop_sampling = threading.Event()

    def sample_peak():
        while not stop_sampling.is_set():
            m = mgmt_metrics()
            try:
                peak[0] = max(peak[0], int(m.get("conexiones_concurrentes", 0)))
            except (TypeError, ValueError):
                pass
            stop_sampling.wait(0.2)

    sampler = threading.Thread(target=sample_peak, daemon=True)
    sampler.start()

    start = time.perf_counter()
    for t in threads:
        t.start()
    for t in threads:
        t.join(DURATION + 30)
    elapsed = time.perf_counter() - start

    stop_sampling.set()
    sampler.join(2)

    ok = [r for r in results if r and r["ok"]]
    bad = [r for r in results if not r or not r["ok"]]
    total_bytes = sum(r["bytes"] for r in ok)
    throughput_mb_s = (total_bytes / elapsed / (1024 * 1024)) if elapsed > 0 else 0.0
    avg_latency_ms = statistics.mean(r["latency"] for r in ok) * 1000 if ok else float("nan")
    reasons = collections.Counter((r["err"] or "?") for r in bad)
    return dict(
        n=n, ok=len(ok), bad=len(bad), elapsed=elapsed,
        total_mb=total_bytes / (1024 * 1024),
        throughput_mb_s=throughput_mb_s,
        per_conn_kb_s=(throughput_mb_s * 1024 / len(ok)) if ok else 0.0,
        avg_latency_ms=avg_latency_ms,
        peak_concurrent=peak[0],
        reasons=reasons,
    )


# ---------------------------------------------------------------- management ----

def mgmt_metrics():
    try:
        s = socket.create_connection(("127.0.0.1", MGMT_PORT), timeout=3)
        f = s.makefile("rw", newline="\n")
        f.readline()  # banner
        f.write("AUTH admin admin\nMETRICS\n")
        f.flush()
        f.readline()  # OK del AUTH
        f.readline()  # OK del METRICS
        metrics = {}
        for line in iter(f.readline, ""):
            line = line.strip()
            if line == ".":
                break
            k, _, v = line.partition("=")
            metrics[k] = v
        s.close()
        return metrics
    except OSError as e:
        return {"error": repr(e)}


# ---------------------------------------------------------------- main ----

HEADER = ("| N | ok | fail | pico concurrentes | MB totales | MB/s agregado | "
          "KB/s por conexion | latencia conexion (ms, prom) | fallas |")
SEP = "|---|----|------|--------------------|------------|----------------|" \
      "--------------------|-------------------------------|--------|"


def fmt_row(r):
    reasons = ", ".join("%s x%d" % (k, v) for k, v in r["reasons"].most_common(3))
    return "| %d | %d | %d | %d | %.1f | %.2f | %.1f | %.1f | %s |" % (
        r["n"], r["ok"], r["bad"], r["peak_concurrent"], r["total_mb"], r["throughput_mb_s"],
        r["per_conn_kb_s"], r["avg_latency_ms"], reasons or "-")


def main():
    if not os.path.exists(SOCKS5D):
        print("no existe %s: correr `make` primero" % SOCKS5D)
        return 2

    # El propio arnes abre hasta ~2 fds por conexion (cliente + su echo), mas el
    # servidor bajo prueba: subir el limite de la familia de procesos entera.
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    want = max(max(LEVELS) * 4 + 256, soft)
    resource.setrlimit(resource.RLIMIT_NOFILE, (min(want, hard), hard))

    with tempfile.TemporaryDirectory() as tmp:
        echo = EchoServer(ECHO_PORT)
        log = open(os.path.join(tmp, "stderr.log"), "w")
        proc = subprocess.Popen(
            [SOCKS5D, "-p", str(SOCKS_PORT), "-P", str(MGMT_PORT),
             "-u", "%s:%s" % (PROXY_USER.decode(), PROXY_PASS.decode())],
            cwd=tmp, stderr=log, stdout=log)
        rows = []
        try:
            for _ in range(50):  # espera a que levante management
                try:
                    socket.create_connection(("127.0.0.1", MGMT_PORT), timeout=0.2).close()
                    break
                except OSError:
                    time.sleep(0.1)

            print("socks5d pid=%d, eco en 127.0.0.1:%d" % (proc.pid, echo.port))
            print(HEADER)
            print(SEP)
            for n in LEVELS:
                r = run_level(n, echo.port)
                rows.append(r)
                print(fmt_row(r))
                m = mgmt_metrics()
                print("    metrics tras el nivel: conexiones_concurrentes=%s conexiones_historicas=%s bytes_totales=%s"
                      % (m.get("conexiones_concurrentes"), m.get("conexiones_historicas"),
                         m.get("bytes_totales")))
                time.sleep(0.5)  # dejar que el servidor drene antes del siguiente nivel
        finally:
            echo.stop()
            proc.send_signal(2)  # SIGINT: apagado ordenado (drena y cierra)
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                proc.kill()
                print("ATENCION: socks5d no cerro con SIGINT, se mato con SIGKILL")
            log.close()
            errlog = open(os.path.join(tmp, "stderr.log")).read()
            if "Sanitizer" in errlog or "runtime error" in errlog:
                print("ATENCION: se encontraron errores de sanitizer en stderr.log")

    with open(RESULTS_MD, "w", encoding="utf-8") as out:
        out.write("<!-- generado por test/stress_test.py, no editar a mano -->\n\n")
        out.write(HEADER + "\n")
        out.write(SEP + "\n")
        for r in rows:
            out.write(fmt_row(r) + "\n")
    print("\nresultados guardados en %s" % RESULTS_MD)
    return 0


if __name__ == "__main__":
    sys.exit(main())
