#!/usr/bin/env python3
"""
Prueba de humo de los timeouts de socks5d (decision D10): idle_timeout y connect_timeout.

    make && python3 test/timeouts_smoke.py            # o SOCKS5D=./socks5d-debug para ASan

Levanta su propio socks5d (en un directorio temporal, para que el access.log no ensucie el
repo), cambia la configuracion por el protocolo de management y mide cuanto tarda el servidor
en cortar. Sale con 0 si todo anda. Los escenarios que dependen de la red (un destino que no
responde) se saltean con un aviso si el sistema no se comporta como se necesita (por ejemplo
WSL1, que emula la red); un SKIP no es una falla.
"""
import os
import socket
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOCKS5D = os.path.abspath(os.environ.get("SOCKS5D", os.path.join(ROOT, "socks5d")))
SOCKS_PORT = int(os.environ.get("SOCKS_PORT", "21090"))
MGMT_PORT = int(os.environ.get("MGMT_PORT", "28090"))

fails = 0
skips = 0


def report(ok, name, detail=""):
    global fails
    print(("ok    " if ok else "FALLA ") + name + (" (" + detail + ")" if detail and not ok else ""))
    if not ok:
        fails += 1


def skip(name, why):
    global skips
    skips += 1
    print("SKIP  " + name + " (" + why + ")")


# ---------------------------------------------------------------- management ----

def mgmt(*lines):
    """Manda comandos al management (ya autenticado) y devuelve las respuestas."""
    s = socket.create_connection(("127.0.0.1", MGMT_PORT), timeout=3)
    f = s.makefile("rw", newline="\n")
    f.readline()  # banner
    out = []
    for line in ("AUTH admin admin",) + lines:
        f.write(line + "\n")
        f.flush()
        out.append(f.readline().strip())
    s.close()
    return out[1:]


# ---------------------------------------------------------------- cliente SOCKS ----

def recv_exact(sock, n):
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        if not chunk:
            raise EOFError("conexion cerrada")
        data += chunk
    return data


def socks_connect(host, port, timeout=10):
    """Hace hello + auth + CONNECT por el proxy. Devuelve (socket, REP)."""
    s = socket.create_connection(("127.0.0.1", SOCKS_PORT), timeout=timeout)
    s.sendall(b"\x05\x01\x02")
    assert recv_exact(s, 2) == b"\x05\x02"
    user, pw = b"alice", b"secret"
    s.sendall(b"\x01" + bytes([len(user)]) + user + bytes([len(pw)]) + pw)
    assert recv_exact(s, 2) == b"\x01\x00"
    s.sendall(b"\x05\x01\x00\x01" + socket.inet_aton(host) + port.to_bytes(2, "big"))
    reply = recv_exact(s, 10)
    return s, reply[1]


def wait_closed(sock, max_seconds):
    """Segundos hasta que el otro lado cierra, o None si sigue abierto pasado el limite."""
    start = time.monotonic()
    sock.settimeout(0.5)
    while time.monotonic() - start < max_seconds:
        try:
            if sock.recv(4096) == b"":
                return time.monotonic() - start
        except socket.timeout:
            pass
        except (ConnectionResetError, BrokenPipeError):
            return time.monotonic() - start
    return None


def listener(backlog=5):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", 0))
    s.listen(backlog)
    return s


# ---------------------------------------------------------------- escenarios ----

def test_idle_handshake():
    mgmt("CONFIG SET idle_timeout 2")
    s = socket.create_connection(("127.0.0.1", SOCKS_PORT))  # conecta y no manda nada
    t = wait_closed(s, 6)
    report(t is not None and 1.5 <= t <= 4.5, "idle: un cliente que no habla se corta en ~2 s",
           "tardo %s" % ("nunca" if t is None else "%.1f s" % t))
    s.close()


def test_idle_copy_and_activity():
    server = listener()
    port = server.getsockname()[1]
    mgmt("CONFIG SET idle_timeout 3")
    s, rep = socks_connect("127.0.0.1", port)
    report(rep == 0, "CONNECT al servidor local", "rep=%d" % rep)
    peer, _ = server.accept()

    # con trafico cada segundo no se corta aunque pase mas que idle_timeout
    last_send = time.monotonic()
    for _ in range(5):
        s.sendall(b"x")
        last_send = time.monotonic()
        time.sleep(1)
    s.settimeout(0.2)
    alive = True
    try:
        alive = s.recv(1) != b""
    except socket.timeout:
        pass
    report(alive, "idle: con trafico la conexion sigue viva (5 s > idle_timeout de 3 s)")

    # en silencio se corta
    t = wait_closed(s, 8)
    idle = None if t is None else time.monotonic() - last_send  # desde el ultimo byte enviado
    report(idle is not None and 2.5 <= idle <= 5, "idle: en COPY sin trafico se corta ~3 s despues del ultimo byte",
           "tardo %s" % ("nunca" if idle is None else "%.1f s" % idle))
    peer.close()
    server.close()


def test_idle_disabled():
    server = listener()
    port = server.getsockname()[1]
    mgmt("CONFIG SET idle_timeout 0")
    s, rep = socks_connect("127.0.0.1", port)
    peer, _ = server.accept()
    t = wait_closed(s, 4)
    report(t is None, "idle_timeout=0 desactiva el corte (4 s sin trafico, sigue abierta)")
    s.close()
    peer.close()
    server.close()


def find_blackhole():
    """Un (host, puerto) cuyo connect() se queda colgado, o None si no se puede conseguir."""
    # 1) un listener sin backlog con la cola de aceptacion llena: Linux descarta los SYN siguientes
    srv = listener(backlog=0)
    port = srv.getsockname()[1]
    fillers = []
    for _ in range(3):
        c = socket.socket()
        c.setblocking(False)
        c.connect_ex(("127.0.0.1", port))
        fillers.append(c)
    time.sleep(0.3)
    probe = socket.socket()
    probe.settimeout(1.0)
    try:
        probe.connect(("127.0.0.1", port))
    except socket.timeout:
        probe.close()
        return ("127.0.0.1", port), (srv, fillers)
    except OSError:
        pass
    probe.close()
    for c in fillers:
        c.close()
    srv.close()
    # 2) una IP que no deberia enrutarse
    probe = socket.socket()
    probe.settimeout(1.0)
    try:
        probe.connect(("10.255.255.1", 81))
    except socket.timeout:
        probe.close()
        return ("10.255.255.1", 81), None
    except OSError:
        pass
    probe.close()
    return None


def test_connect_timeout():
    found = find_blackhole()
    if found is None:
        skip("connect_timeout", "no hay un destino que deje el connect() colgado en este sistema")
        return
    (host, port), keep = found
    mgmt("CONFIG SET idle_timeout 0", "CONFIG SET connect_timeout 2")
    start = time.monotonic()
    s, rep = socks_connect(host, port, timeout=15)
    took = time.monotonic() - start
    report(rep == 0x06, "connect_timeout: un destino que no responde da REP 0x06 (TTL expired)",
           "rep=0x%02x" % rep)
    report(1.5 <= took <= 5, "connect_timeout: responde en ~2 s", "tardo %.1f s" % took)
    s.close()

    # cambiar el timeout en caliente alcanza a un connect que ya esta en curso
    mgmt("CONFIG SET connect_timeout 60")
    result = {}
    import threading

    def attempt():
        try:
            c, r = socks_connect(host, port, timeout=20)
            result["rep"] = r
            c.close()
        except Exception as e:  # pragma: no cover
            result["err"] = repr(e)

    t = threading.Thread(target=attempt)
    t0 = time.monotonic()
    t.start()
    time.sleep(1.5)
    mgmt("CONFIG SET connect_timeout 2")
    t.join(10)
    took = time.monotonic() - t0
    report(result.get("rep") == 0x06 and took < 8,
           "connect_timeout: bajarlo en caliente corta un connect que ya estaba en curso",
           "resultado=%s, tardo %.1f s" % (result, took))
    if keep:
        keep[0].close()
        for c in keep[1]:
            c.close()




def test_no_connections_left():
    """Despues de todos los cortes no queda ninguna conexion contada como abierta."""
    time.sleep(1.5)
    s = socket.create_connection(("127.0.0.1", MGMT_PORT), timeout=3)
    f = s.makefile("rw", newline="\n")
    f.readline()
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
    report(metrics.get("conexiones_concurrentes") == "0",
           "no quedan conexiones abiertas tras los timeouts",
           "conexiones_concurrentes=%s" % metrics.get("conexiones_concurrentes"))


def main():
    if not os.path.exists(SOCKS5D):
        print("no existe %s: correr `make` primero" % SOCKS5D)
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        log = open(os.path.join(tmp, "stderr.log"), "w")
        proc = subprocess.Popen(
            [SOCKS5D, "-p", str(SOCKS_PORT), "-P", str(MGMT_PORT), "-u", "alice:secret"],
            cwd=tmp, stderr=log, stdout=log)
        try:
            for _ in range(50):  # espera a que escuche
                try:
                    socket.create_connection(("127.0.0.1", MGMT_PORT), timeout=0.2).close()
                    break
                except OSError:
                    time.sleep(0.1)
            test_idle_handshake()
            test_idle_copy_and_activity()
            test_idle_disabled()
            test_connect_timeout()
            test_no_connections_left()
            alog = os.path.join(tmp, "access.log")
            if os.path.exists(alog) and "rep=0x06" in open(alog).read():
                report(True, "el access log registra rep=0x06")
        finally:
            proc.send_signal(2)  # SIGINT: cierre ordenado (ASan chequea leaks)
            try:
                proc.wait(5)
            except subprocess.TimeoutExpired:
                proc.kill()
                report(False, "el servidor cierra con SIGINT")
            log.close()
            errlog = open(os.path.join(tmp, "stderr.log")).read()
            if "Sanitizer" in errlog or "runtime error" in errlog:
                report(False, "sin errores de sanitizer", errlog[-400:])
    print("timeouts_smoke: %s%s" % ("todo bien" if fails == 0 else "%d fallas" % fails,
                                    ", %d saltados" % skips if skips else ""))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
