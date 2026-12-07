<!-- generado por test/stress_test.py, no editar a mano -->

| N | ok | fail | pico concurrentes | MB totales | MB/s agregado | KB/s por conexion | latencia conexion (ms, prom) | fallas |
|---|----|------|--------------------|------------|----------------|--------------------|-------------------------------|--------|
| 10 | 10 | 0 | 10 | 506.2 | 100.34 | 10274.8 | 12.6 | - |
| 50 | 50 | 0 | 50 | 488.8 | 95.24 | 1950.6 | 28.1 | - |
| 100 | 100 | 0 | 100 | 468.2 | 87.37 | 894.7 | 68.9 | - |
| 200 | 200 | 0 | 200 | 518.6 | 82.10 | 420.4 | 206.7 | - |
| 300 | 300 | 0 | 300 | 577.0 | 74.37 | 253.9 | 345.6 | - |
| 400 | 391 | 9 | 400 | 633.2 | 70.70 | 185.2 | 283.6 | EOFError('conexion cerrada (0/32768 bytes)') x9 |
| 500 | 482 | 18 | 413 | 859.1 | 75.75 | 160.9 | 201.6 | EOFError('conexion cerrada (0/32768 bytes)') x18 |
| 520 | 453 | 67 | 428 | 836.4 | 76.81 | 173.6 | 148.5 | EOFError('conexion cerrada (0/32768 bytes)') x67 |
| 560 | 500 | 60 | 426 | 876.6 | 75.73 | 155.1 | 233.7 | EOFError('conexion cerrada (0/32768 bytes)') x60 |
| 600 | 567 | 33 | 422 | 949.9 | 72.44 | 130.8 | 463.4 | EOFError('conexion cerrada (0/32768 bytes)') x32, EOFError('conexion cerrada (0/2 bytes)') x1 |
