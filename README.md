# minihttpd-epoll

[![CI](https://github.com/stiv001/minihttpd-epoll/actions/workflows/ci.yml/badge.svg)](https://github.com/stiv001/minihttpd-epoll/actions/workflows/ci.yml)

Servidor HTTP/1.1 de archivos estáticos escrito en C para Linux, sin librerías externas. Atiende a muchos clientes a la vez con **un solo hilo** usando `epoll`.

> **English:** a small static-file HTTP/1.1 server in C for Linux. Single-threaded, event-driven with `epoll`, zero-copy with `sendfile`, tested over real sockets.

## Qué hace

- **Un hilo, muchos clientes:** sockets no bloqueantes vigilados con `epoll`. Un cliente lento no detiene a los demás.
- **HTTP/1.1:** `GET` y `HEAD`, conexiones persistentes, peticiones seguidas sin esperar respuesta (*pipelining*) y peticiones que llegan en partes.
- **Archivos grandes** enviados con `sendfile`, sin copiarlos a la memoria del programa.
- **Seguridad:** no se puede salir de `www/` (ni con `..`, ni con `%2e%2e`, ni con enlaces simbólicos), los buffers tienen límite y las conexiones inactivas se cierran.

## Cómo usarlo

Necesita Linux (o WSL), `gcc` y `make`.

```bash
make
./minihttpd            # puerto 8080
./minihttpd 9000       # otro puerto
./minihttpd 9000 10    # y cierra a los 10 segundos de inactividad
```

Luego abre <http://localhost:8080>. Hay que ejecutarlo desde la carpeta del proyecto, porque sirve la carpeta `www/`.

## Cómo funciona

```mermaid
flowchart LR
    A[epoll_wait] -->|cliente nuevo| B[accept4]
    A -->|EPOLLIN| C[recibir]
    C -->|petición completa| D[leer_peticion]
    D --> E[abrir_archivo]
    E --> F[armar_cabecera]
    F --> A
    A -->|EPOLLOUT| G[enviar_pedacito]
    G -->|falta más| A
    G -->|terminó: keep-alive| C
    G -->|terminó: close| H[cerrar_cliente]
```

| Archivo | Qué hace |
|---|---|
| `src/main.c` | Bucle de `epoll` y estado de cada cliente |
| `src/http.c` | Lee la petición y arma la respuesta |
| `src/files.c` | Busca el archivo y comprueba que esté dentro de `www/` |
| `src/mime.c` | Tipo de contenido según la extensión |
| `src/server.c` | Crea el socket que escucha |

## Pruebas

```bash
make test           # arranca el servidor y le habla por sockets
make test-memoria   # lo mismo con AddressSanitizer y UBSan
```

Son 20 pruebas (Python, sin dependencias): respuestas y errores, intentos de salir de `www/`, clientes lentos, 200 conexiones simultáneas, *pipelining* y cierre por inactividad. Se ejecutan en cada cambio con GitHub Actions.

## Límites

Es un proyecto para aprender cómo funciona un servidor por dentro, no para producción: no tiene TLS, caché, compresión ni descargas parciales (`Range`), y admite unos 490 clientes a la vez.

## Origen

Nació como proyecto universitario en la Escuela Politécnica Nacional. La versión entregada está en la etiqueta [`v1.0-entrega`](https://github.com/stiv001/minihttpd-epoll/tree/v1.0-entrega) y el proceso, con los errores que fui encontrando, en [docs/desarrollo.md](docs/desarrollo.md).

## Licencia

[MIT](LICENSE). El logo de `www/image.png` pertenece a la Escuela Politécnica Nacional.
