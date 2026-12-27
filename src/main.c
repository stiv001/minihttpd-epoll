// main.c - servidor HTTP con epoll

#define _GNU_SOURCE // accept4

#include <sys/epoll.h>
#include <sys/sendfile.h>
#include <sys/socket.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "files.h"
#include "http.h"
#include "mime.h"
#include "server.h"

#define QLEN            128   // clientes que esperan el accept
#define MAXIMO_AVISOS   64    // avisos que se atienden por vuelta
#define MAXIMO_SOCKETS  500   // numero de socket mas alto que aceptamos.
                              // Cada cliente puede tener ademas un archivo
                              // abierto y Linux da 1024 en total
#define TAMANO_PEDACITO 65536 // bytes del archivo que se mandan por aviso
#define SEGUNDOS_INACTIVO 30  // sin movimiento por este tiempo: cerrar

// un cuaderno por cliente: la posicion es el numero de su socket
struct cliente {
	int    conectado;                     // 1 = este cuaderno esta en uso
	time_t ultimo_movimiento;             // ultima vez que recibio o envio
	char   texto[TAMANO_MAXIMO_PETICION]; // lo que ha llegado
	int    bytes_texto;                   // cuanto hay en texto
	char   respuesta[512];                // cabecera (o el error completo)
	int    bytes_respuesta;               // cuanto ocupa la respuesta
	int    bytes_enviados;                // cuanto de ella ya se envio
	int    archivo;                       // archivo a enviar (-1 = ninguno)
	long   faltan;                        // bytes del archivo por enviar
	int    cerrar;                        // 1 = cerrar al terminar
};

static struct cliente clientes[MAXIMO_SOCKETS];
static int            lista_vigilancia; // la lista de epoll

static volatile sig_atomic_t terminar = 0; // 1 = llego Ctrl+C o SIGTERM

static void
pedir_terminar(int senal)
{
	(void)senal;
	terminar = 1;
}

// segundos: reloj que nunca retrocede, aunque cambien la hora del equipo
static time_t
segundos(void)
{
	struct timespec ahora;

	clock_gettime(CLOCK_MONOTONIC, &ahora);
	return ahora.tv_sec;
}

// vigilar: cambia el aviso que esperamos de un cliente (EPOLLIN o EPOLLOUT)
static void
vigilar(int operacion, int socket_cliente, unsigned int avisos)
{
	struct epoll_event cambio;

	memset(&cambio, 0, sizeof(cambio));
	cambio.events = avisos;
	cambio.data.fd = socket_cliente;
	if (epoll_ctl(lista_vigilancia, operacion, socket_cliente,
	              &cambio) < 0)
		perror("epoll_ctl");
}

// cerrar_cliente: cierra el archivo que se le estaba enviando (si habia)
// y la conexion. Al cerrar el socket, epoll deja de vigilarlo solo.
static void
cerrar_cliente(int socket_cliente)
{
	struct cliente *cliente = &clientes[socket_cliente];
	char            sobrante[4096]; // lo que mando y no vamos a usar
	int             i;

	if (cliente->archivo >= 0)
		close(cliente->archivo);
	cliente->archivo = -1;
	cliente->conectado = 0;

	// si se cierra con datos sin leer, Linux manda un RST y el cliente
	// puede perder la respuesta. Se descarta lo que ya llego, con limite
	shutdown(socket_cliente, SHUT_WR);
	for (i = 0; i < 16; i++)
		if (recv(socket_cliente, sobrante, sizeof(sobrante), 0) <= 0)
			break;
	close(socket_cliente);
}

// preparar_respuesta: si ya hay una peticion completa en el cuaderno, la
// lee, abre el archivo y deja lista la respuesta para enviarla
static void
preparar_respuesta(int socket_cliente)
{
	struct cliente *cliente = &clientes[socket_cliente];
	struct peticion peticion;     // la peticion ya separada
	char           *fin;          // donde termina la peticion
	int             codigo_estado;
	int             solo_cabecera; // 1 = HEAD, no se manda el archivo
	int             usados;        // bytes que ocupo esta peticion

	// la peticion termina con una linea vacia: \r\n\r\n
	fin = strstr(cliente->texto, "\r\n\r\n");
	if (fin == NULL && cliente->bytes_texto < TAMANO_MAXIMO_PETICION - 1)
		return; // falta, pero cabe: esperar el resto

	if (fin == NULL) { // no cabe
		memset(&peticion, 0, sizeof(peticion));
		peticion.cerrar = 1;
		codigo_estado = 400;
		usados = cliente->bytes_texto;
	} else {
		fin[2] = '\0'; // no leer mas alla de esta peticion
		codigo_estado = leer_peticion(cliente->texto, &peticion);
		usados = fin + 4 - cliente->texto;
	}
	// si ya llego parte de la siguiente peticion, pasarla al inicio
	cliente->bytes_texto -= usados;
	memmove(cliente->texto, cliente->texto + usados,
	        cliente->bytes_texto);
	cliente->texto[cliente->bytes_texto] = '\0';

	if (codigo_estado == 200) { // la peticion esta bien: buscar el archivo
		if (strcmp(peticion.ruta, "/") == 0) // la portada
			snprintf(peticion.ruta, sizeof(peticion.ruta),
			         "/index.html");
		codigo_estado = abrir_archivo(peticion.ruta, &cliente->archivo,
		                              &cliente->faltan);
	}
	solo_cabecera = strcmp(peticion.metodo, "HEAD") == 0;
	printf("[socket %d] %s %s -> %d\n", socket_cliente, peticion.metodo,
	       peticion.ruta, codigo_estado);

	cliente->bytes_enviados = 0;
	if (codigo_estado == 200) {
		cliente->cerrar = peticion.cerrar;
		cliente->bytes_respuesta = armar_cabecera(
		    cliente->respuesta, sizeof(cliente->respuesta), 200,
		    tipo_mime(peticion.ruta), cliente->faltan,
		    cliente->cerrar);
	} else {
		cliente->cerrar = 1;
		cliente->bytes_respuesta = armar_error(
		    cliente->respuesta, sizeof(cliente->respuesta),
		    codigo_estado, solo_cabecera);
	}
	if (solo_cabecera && cliente->archivo >= 0) {
		close(cliente->archivo);
		cliente->archivo = -1;
	}

	// desde ahora avisar cuando se le pueda enviar (EPOLLOUT),
	// ya no cuando mande datos (EPOLLIN)
	vigilar(EPOLL_CTL_MOD, socket_cliente, EPOLLOUT);
}

// recibir: guarda lo que llego a continuacion de lo que ya habia
static void
recibir(int socket_cliente)
{
	struct cliente *cliente = &clientes[socket_cliente];
	ssize_t         bytes_nuevos; // lo que trajo este recv

	bytes_nuevos = recv(socket_cliente,
	                    cliente->texto + cliente->bytes_texto,
	                    TAMANO_MAXIMO_PETICION - 1 - cliente->bytes_texto,
	                    0);
	if (bytes_nuevos < 0 && (errno == EAGAIN || errno == EINTR))
		return; // falsa alarma: esperar otro aviso
	if (bytes_nuevos <= 0) { // 0: el cliente cerro, -1: error
		cerrar_cliente(socket_cliente);
		return;
	}
	cliente->bytes_texto += bytes_nuevos;
	cliente->texto[cliente->bytes_texto] = '\0';
	preparar_respuesta(socket_cliente);
}

// enviar_pedacito: manda lo que se pueda de la respuesta y vuelve. Asi un
// archivo grande o un cliente lento no dejan esperando a los demas.
static void
enviar_pedacito(int socket_cliente)
{
	struct cliente *cliente = &clientes[socket_cliente];
	ssize_t         enviados; // puede ser menos de lo que pedimos

	if (cliente->bytes_enviados < cliente->bytes_respuesta) {
		enviados = send(socket_cliente,
		                cliente->respuesta + cliente->bytes_enviados,
		                cliente->bytes_respuesta -
		                    cliente->bytes_enviados,
		                0);
		if (enviados > 0)
			cliente->bytes_enviados += enviados;
	} else {
		// sendfile copia del archivo al socket dentro del kernel y
		// recuerda en que parte del archivo se quedo
		enviados = sendfile(socket_cliente, cliente->archivo, NULL,
		                    cliente->faltan < TAMANO_PEDACITO
		                        ? cliente->faltan
		                        : TAMANO_PEDACITO);
		if (enviados > 0)
			cliente->faltan -= enviados;
	}
	if (enviados < 0 && (errno == EAGAIN || errno == EINTR))
		return; // no cabe mas por ahora: esperar otro aviso
	if (enviados <= 0) { // fallo, o el archivo se acorto mientras se enviaba
		cerrar_cliente(socket_cliente);
		return;
	}

	if (cliente->bytes_enviados < cliente->bytes_respuesta ||
	    (cliente->archivo >= 0 && cliente->faltan > 0))
		return; // falta mas: el resto en los siguientes avisos

	// se termino la respuesta
	if (cliente->cerrar) {
		cerrar_cliente(socket_cliente);
		return;
	}
	if (cliente->archivo >= 0)
		close(cliente->archivo);
	cliente->archivo = -1;
	vigilar(EPOLL_CTL_MOD, socket_cliente, EPOLLIN);
	preparar_respuesta(socket_cliente); // quiza ya mando la siguiente
}

// aceptar_cliente: recibe a un cliente nuevo y le da un cuaderno vacio
static void
aceptar_cliente(int socket_servidor)
{
	int             nsd; // socket del cliente nuevo
	struct cliente *cliente;

	nsd = accept4(socket_servidor, NULL, NULL,
	              SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (nsd < 0)
		return;
	if (nsd >= MAXIMO_SOCKETS) { // no cabe
		close(nsd);
		return;
	}
	cliente = &clientes[nsd];
	memset(cliente, 0, sizeof(*cliente));
	cliente->conectado = 1;
	cliente->archivo = -1;
	cliente->ultimo_movimiento = segundos();
	vigilar(EPOLL_CTL_ADD, nsd, EPOLLIN);
}

// cerrar_inactivos: cierra a los que llevan mucho tiempo sin moverse. Sin
// esto, alguien podria abrir conexiones calladas hasta llenar el servidor.
static void
cerrar_inactivos(int limite)
{
	time_t ahora = segundos();
	int    i;

	for (i = 0; i < MAXIMO_SOCKETS; i++)
		if (clientes[i].conectado &&
		    ahora - clientes[i].ultimo_movimiento >= limite)
			cerrar_cliente(i);
}

int
main(int argc, char *argv[])
{
	const char        *puerto = "8080"; // puerto por defecto
	int                limite = SEGUNDOS_INACTIVO;
	int                sd;                    // socket pasivo
	struct epoll_event avisos[MAXIMO_AVISOS]; // avisos que llegan
	struct sigaction   accion;                // que hacer con Ctrl+C
	int                cantidad_avisos, i;
	int                socket_con_aviso; // de quien es el aviso

	if (argc > 1) // ./minihttpd 9000
		puerto = argv[1];
	if (argc > 2) // ./minihttpd 9000 10
		limite = atoi(argv[2]);
	if (argc > 3 || limite <= 0) {
		fprintf(stderr, "uso: %s [puerto] [segundos_inactivo]\n",
		        argv[0]);
		return 1;
	}

	signal(SIGPIPE, SIG_IGN); // si un cliente se va antes, no morir
	memset(&accion, 0, sizeof(accion));
	accion.sa_handler = pedir_terminar;
	sigaction(SIGINT, &accion, NULL);
	sigaction(SIGTERM, &accion, NULL);
	setvbuf(stdout, NULL, _IOLBF, 0); // cada linea del log sale enseguida

	sd = passiveTCP(puerto, QLEN);
	lista_vigilancia = epoll_create1(EPOLL_CLOEXEC);
	if (lista_vigilancia < 0) {
		perror("epoll_create1");
		return 1;
	}
	vigilar(EPOLL_CTL_ADD, sd, EPOLLIN); // avisar cuando llegue alguien
	printf("minihttpd escuchando en el puerto %s\n", puerto);

	while (!terminar) {
		// unico lugar donde el servidor duerme, un segundo como maximo
		cantidad_avisos = epoll_wait(lista_vigilancia, avisos,
		                             MAXIMO_AVISOS, 1000);
		for (i = 0; i < cantidad_avisos; i++) {
			socket_con_aviso = avisos[i].data.fd;
			if (socket_con_aviso == sd) {
				aceptar_cliente(sd);
				continue;
			}
			clientes[socket_con_aviso].ultimo_movimiento =
			    segundos();
			if (avisos[i].events & (EPOLLERR | EPOLLHUP))
				cerrar_cliente(socket_con_aviso);
			else if (avisos[i].events & EPOLLOUT)
				enviar_pedacito(socket_con_aviso);
			else
				recibir(socket_con_aviso);
		}
		cerrar_inactivos(limite);
	}

	printf("minihttpd terminado\n");
	for (i = 0; i < MAXIMO_SOCKETS; i++)
		if (clientes[i].conectado)
			cerrar_cliente(i);
	close(lista_vigilancia);
	close(sd);
	return 0;
}
