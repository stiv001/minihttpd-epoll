"""Pruebas de minihttpd: arranca el servidor de verdad y le habla por sockets.

Uso: make test   (o MINIHTTPD=/ruta/al/binario python3 tests/test_minihttpd.py)
"""
import hashlib
import os
import socket
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

RAIZ = Path(__file__).resolve().parent.parent
BINARIO = Path(os.environ.get("MINIHTTPD", RAIZ / "minihttpd")).resolve()
SEGUNDOS_INACTIVO = 3


def puerto_libre():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def leer_respuesta(archivo, con_cuerpo=True):
    """Lee una respuesta y devuelve (codigo, headers, cuerpo)."""
    primera = archivo.readline()
    if not primera:
        raise ConnectionError("el servidor cerro la conexion sin responder")
    headers = {}
    while (linea := archivo.readline().strip()):
        nombre, valor = linea.decode().split(":", 1)
        headers[nombre.lower()] = valor.strip()
    cuerpo = archivo.read(int(headers["content-length"])) if con_cuerpo else b""
    return int(primera.split()[1]), headers, cuerpo


class PruebasMinihttpd(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.carpeta = tempfile.TemporaryDirectory()
        base = Path(cls.carpeta.name)
        www = base / "www"
        www.mkdir()
        (www / "index.html").write_text("<h1>hola</h1>")
        (www / "estilo.css").write_text("body{}")
        (www / "FOTO.PNG").write_bytes(b"\x89PNG")
        (www / "vacio.txt").write_bytes(b"")
        (www / "con espacio.txt").write_text("espacio")
        (www / "sub").mkdir()
        cls.grande = os.urandom(8 * 1024 * 1024)
        (www / "grande.bin").write_bytes(cls.grande)
        # cosas que NO se deben poder leer
        (base / "secreto.txt").write_text("secreto")
        (base / "www-privado").mkdir()
        (base / "www-privado" / "clave.txt").write_text("secreto")
        (www / "enlace.txt").symlink_to(base / "secreto.txt")
        os.mkfifo(www / "tuberia")

        cls.puerto = puerto_libre()
        cls.registro = open(base / "registro.txt", "w+")
        cls.servidor = subprocess.Popen(
            [str(BINARIO), str(cls.puerto), str(SEGUNDOS_INACTIVO)],
            cwd=base, stdout=cls.registro, stderr=subprocess.STDOUT)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", cls.puerto), 1).close()
                return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("el servidor no arranco")

    @classmethod
    def tearDownClass(cls):
        cls.servidor.terminate()
        codigo = cls.servidor.wait(10)
        cls.registro.seek(0)
        salida = cls.registro.read()
        cls.registro.close()
        cls.carpeta.cleanup()
        if codigo != 0:
            raise AssertionError(f"el servidor termino con {codigo}:\n{salida[-3000:]}")

    def conectar(self):
        s = socket.create_connection(("127.0.0.1", self.puerto), 5)
        self.addCleanup(s.close)
        archivo = s.makefile("rb")
        self.addCleanup(archivo.close)
        return s, archivo

    def pedir(self, ruta="/", metodo="GET", version="HTTP/1.1", extra=""):
        s, archivo = self.conectar()
        s.sendall(f"{metodo} {ruta} {version}\r\nHost: prueba\r\n{extra}\r\n".encode())
        return leer_respuesta(archivo, con_cuerpo=metodo != "HEAD")

    def sigue_abierta(self, s):
        s.settimeout(0.5)
        try:
            return s.recv(1) != b""
        except socket.timeout:
            return True

    # --- respuestas normales

    def test_portada(self):
        codigo, headers, cuerpo = self.pedir("/")
        self.assertEqual((codigo, cuerpo), (200, b"<h1>hola</h1>"))
        self.assertTrue(headers["content-type"].startswith("text/html"))

    def test_tipos_de_contenido(self):
        for ruta, tipo in (("/estilo.css", "text/css"), ("/FOTO.PNG", "image/png"),
                           ("/grande.bin", "application/octet-stream")):
            with self.subTest(ruta=ruta):
                self.assertTrue(self.pedir(ruta)[1]["content-type"].startswith(tipo))

    def test_archivo_vacio(self):
        self.assertEqual(self.pedir("/vacio.txt")[::2], (200, b""))

    def test_head_no_manda_cuerpo(self):
        s, archivo = self.conectar()
        s.sendall(b"HEAD / HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n")
        codigo, headers, _ = leer_respuesta(archivo, con_cuerpo=False)
        self.assertEqual((codigo, headers["content-length"]), (200, "13"))
        self.assertEqual(archivo.read(), b"")

    def test_ignora_la_consulta(self):
        self.assertEqual(self.pedir("/estilo.css?v=2")[0], 200)

    def test_ruta_con_espacio_codificado(self):
        self.assertEqual(self.pedir("/con%20espacio.txt")[2], b"espacio")

    # --- errores

    def test_no_existe(self):
        self.assertEqual(self.pedir("/nada.html")[0], 404)

    def test_metodo_no_permitido(self):
        codigo, headers, _ = self.pedir("/", metodo="POST")
        self.assertEqual((codigo, headers.get("allow")), (405, "GET, HEAD"))

    def test_peticiones_mal_escritas(self):
        for texto in (b"hola\r\n\r\n", b"GET sin-barra HTTP/1.1\r\nHost: a\r\n\r\n",
                      b"GET / OTRO/1.1\r\nHost: a\r\n\r\n", b"GET / HTTP/1.1\r\n\r\n",
                      b"GET /%zz HTTP/1.1\r\nHost: a\r\n\r\n",
                      b"GET /index.html%00.png HTTP/1.1\r\nHost: a\r\n\r\n"):
            with self.subTest(texto=texto):
                s, archivo = self.conectar()
                s.sendall(texto)
                self.assertEqual(leer_respuesta(archivo)[0], 400)

    def test_peticion_demasiado_grande(self):
        s, archivo = self.conectar()
        s.sendall(b"GET / HTTP/1.1\r\nHost: a\r\nX: " + b"a" * 20000)
        self.assertEqual(leer_respuesta(archivo)[0], 400)

    # --- seguridad

    def test_no_se_sale_de_www(self):
        for ruta in ("/../secreto.txt", "/%2e%2e/secreto.txt", "/..%2fsecreto.txt",
                     "/sub/../../secreto.txt", "/../www-privado/clave.txt", "/enlace.txt"):
            with self.subTest(ruta=ruta):
                codigo, _, cuerpo = self.pedir(ruta)
                self.assertEqual(codigo, 403)
                self.assertNotIn(b"secreto", cuerpo)

    def test_carpetas_y_tuberias_prohibidas(self):
        self.assertEqual(self.pedir("/sub")[0], 403)
        self.assertEqual(self.pedir("/tuberia")[0], 403)

    # --- conexiones

    def test_varias_peticiones_en_la_misma_conexion(self):
        s, archivo = self.conectar()
        for _ in range(3):
            s.sendall(b"GET / HTTP/1.1\r\nHost: a\r\n\r\n")
            self.assertEqual(leer_respuesta(archivo)[0], 200)

    def test_peticiones_seguidas_sin_esperar_respuesta(self):
        s, archivo = self.conectar()
        s.sendall(b"GET / HTTP/1.1\r\nHost: a\r\n\r\nGET /estilo.css HTTP/1.1\r\nHost: a\r\n\r\n")
        self.assertEqual(leer_respuesta(archivo)[2], b"<h1>hola</h1>")
        self.assertEqual(leer_respuesta(archivo)[2], b"body{}")

    def test_peticion_en_partes(self):
        s, archivo = self.conectar()
        for parte in (b"GET / HT", b"TP/1.1\r\nHo", b"st: a\r\n\r", b"\n"):
            s.sendall(parte)
            time.sleep(0.05)
        self.assertEqual(leer_respuesta(archivo)[0], 200)

    def test_connection_close(self):
        for header in (b"Connection: close", b"connection:CLOSE"):
            with self.subTest(header=header):
                s, archivo = self.conectar()
                s.sendall(b"GET / HTTP/1.1\r\nHost: a\r\n" + header + b"\r\n\r\n")
                self.assertEqual(leer_respuesta(archivo)[1]["connection"], "close")
                self.assertFalse(self.sigue_abierta(s))

    def test_http_1_0_cierra(self):
        s, archivo = self.conectar()
        s.sendall(b"GET / HTTP/1.0\r\n\r\n")
        self.assertEqual(leer_respuesta(archivo)[0], 200)
        self.assertFalse(self.sigue_abierta(s))

    def test_cliente_lento_recibe_todo_y_no_bloquea(self):
        lento = socket.socket()
        self.addCleanup(lento.close)
        lento.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        lento.settimeout(10)
        lento.connect(("127.0.0.1", self.puerto))
        lento.sendall(b"GET /grande.bin HTTP/1.1\r\nHost: a\r\n\r\n")
        time.sleep(0.5)  # no lee nada: el servidor ya no puede enviarle mas
        inicio = time.monotonic()
        self.assertEqual(self.pedir("/")[0], 200)
        self.assertLess(time.monotonic() - inicio, 1)
        with lento.makefile("rb") as archivo:
            cuerpo = leer_respuesta(archivo)[2]
        self.assertEqual(hashlib.sha256(cuerpo).digest(),
                         hashlib.sha256(self.grande).digest())

    def test_muchos_clientes_a_la_vez(self):
        conexiones = [self.conectar() for _ in range(200)]
        for s, _ in conexiones:
            s.sendall(b"GET / HTTP/1.1\r\nHost: a\r\n\r\n")
        for _, archivo in conexiones:
            self.assertEqual(leer_respuesta(archivo)[0], 200)

    def test_cierra_a_los_inactivos(self):
        s, _ = self.conectar()
        s.sendall(b"GET / HT")  # nunca termina la peticion
        s.settimeout(SEGUNDOS_INACTIVO + 4)
        self.assertEqual(s.recv(1), b"")


if __name__ == "__main__":
    unittest.main(verbosity=2)
