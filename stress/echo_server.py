#!/usr/bin/env python3
"""
Servidor TCP de eco para pruebas de stress de socks5d.
Lee bytes de cada cliente y los devuelve sin modificar.

Uso:
    python3 stress/echo_server.py [--host 127.0.0.1] [--port 9000]
"""
import argparse
import asyncio


async def handle(reader, writer):
    try:
        while True:
            data = await reader.read(4096)
            if not data:
                break
            writer.write(data)
            await writer.drain()
    except (ConnectionResetError, BrokenPipeError, asyncio.IncompleteReadError):
        pass
    finally:
        writer.close()


async def serve(host, port):
    srv = await asyncio.start_server(handle, host, port)
    addrs = ', '.join(str(s.getsockname()) for s in srv.sockets)
    print(f'Echo server on {addrs}  (Ctrl-C para detener)', flush=True)
    async with srv:
        await srv.serve_forever()


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--host', default='127.0.0.1')
    p.add_argument('--port', type=int, default=9000)
    args = p.parse_args()
    try:
        asyncio.run(serve(args.host, args.port))
    except KeyboardInterrupt:
        pass
