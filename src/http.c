// http.c - leer_peticion, armar_cabecera, armar_error

#define _GNU_SOURCE // strcasestr

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "http.h"

// buscar_header: devuelve donde empieza el valor de un header o NULL.
// nombre va con el salto de linea y los dos puntos: "\r\nHost:".
// En HTTP el nombre de un header no distingue mayusculas de minusculas.
static const char *
buscar_header(const char *texto, const char *nombre)
{
	const char *valor;

	valor = strcasestr(texto, nombre);
	if (valor == NULL)
		return NULL;
	valor += strlen(nombre);
	while (*valor == ' ' || *valor == '\t')
		valor++;
	return valor;
}

// decodificar_ruta: quita la ?consulta y cambia los %XX por su letra
// (%20 es un espacio). Devuelve 0 si esta bien y -1 si esta mal escrita.
static int
decodificar_ruta(char *ruta)
{
	char *leer = ruta;     // por donde vamos leyendo
	char *escribir = ruta; // donde se escribe el resultado
	char  hexa[3] = "";    // los dos digitos despues del %

	ruta[strcspn(ruta, "?#")] = '\0';
	while (*leer != '\0') {
		if (*leer != '%') {
			*escribir++ = *leer++;
			continue;
		}
		if (!isxdigit((unsigned char)leer[1]) ||
		    !isxdigit((unsigned char)leer[2]))
			return -1;
		hexa[0] = leer[1];
		hexa[1] = leer[2];
		*escribir = (char)strtol(hexa, NULL, 16);
		if (*escribir == '\0') // %00 cortaria la ruta
			return -1;
		escribir++;
		leer += 3;
	}
	*escribir = '\0';
	return 0;
}

// leer_peticion: separa el texto recibido en partes y devuelve el codigo
// de estado (200 valida, 400 mal escrita, 405 metodo no permitido)
int
leer_peticion(const char *texto_recibido, struct peticion *peticion)
{
	const char *valor; // donde empieza el valor de un header

	memset(peticion, 0, sizeof(*peticion)); // todo vacio al empezar
	peticion->cerrar = 1; // si algo sale mal, se responde y se cierra

	// primera linea: GET /ruta HTTP/1.1
	// los numeros limitan cuanto se copia en cada campo
	if (sscanf(texto_recibido, "%7s %1023s %15s", peticion->metodo,
	           peticion->ruta, peticion->version) != 3)
		return 400; // no vinieron las 3 partes
	if (peticion->ruta[0] != '/' ||
	    strncmp(peticion->version, "HTTP/1.", 7) != 0)
		return 400; // ruta o version mal escritas
	if (decodificar_ruta(peticion->ruta) < 0)
		return 400;
	if (strcmp(peticion->metodo, "GET") != 0 &&
	    strcmp(peticion->metodo, "HEAD") != 0)
		return 405;

	valor = buscar_header(texto_recibido, "\r\nHost:");
	if (valor != NULL)
		sscanf(valor, "%255[^\r]", peticion->host);
	else if (strcmp(peticion->version, "HTTP/1.1") == 0)
		return 400; // en HTTP/1.1 el header Host es obligatorio

	valor = buscar_header(texto_recibido, "\r\nConnection:");
	if (valor != NULL)
		sscanf(valor, "%31[^\r]", peticion->conexion);

	valor = buscar_header(texto_recibido, "\r\nUser-Agent:");
	if (valor != NULL)
		sscanf(valor, "%255[^\r]", peticion->programa_cliente);

	// HTTP/1.1 deja la conexion abierta salvo que pidan "close";
	// HTTP/1.0 la cierra salvo que pidan "keep-alive"
	if (strcmp(peticion->version, "HTTP/1.0") == 0)
		peticion->cerrar =
		    strcasecmp(peticion->conexion, "keep-alive") != 0;
	else
		peticion->cerrar =
		    strcasecmp(peticion->conexion, "close") == 0;

	// un GET no deberia traer cuerpo. Si lo trae no lo leemos, asi que
	// hay que cerrar para no confundirlo con la siguiente peticion
	if (buscar_header(texto_recibido, "\r\nContent-Length:") != NULL ||
	    buscar_header(texto_recibido, "\r\nTransfer-Encoding:") != NULL)
		peticion->cerrar = 1;

	return 200;
}

// frase_del_codigo: el texto que va junto al numero en la respuesta
static const char *
frase_del_codigo(int codigo_estado)
{
	switch (codigo_estado) {
	case 200: return "OK";
	case 400: return "Bad Request";
	case 403: return "Forbidden";
	case 404: return "Not Found";
	case 405: return "Method Not Allowed";
	default:  return "Internal Server Error";
	}
}

// armar_cabecera: escribe en destino la linea de estado y los headers.
// Devuelve cuantos bytes ocupo.
int
armar_cabecera(char *destino, size_t tamano, int codigo_estado,
               const char *tipo_contenido, long bytes_cuerpo, int cerrar)
{
	return snprintf(destino, tamano,
	                "HTTP/1.1 %d %s\r\n"
	                "Content-Type: %s\r\n"
	                "Content-Length: %ld\r\n"
	                "%s"
	                "X-Content-Type-Options: nosniff\r\n"
	                "Connection: %s\r\n"
	                "\r\n",
	                codigo_estado, frase_del_codigo(codigo_estado),
	                tipo_contenido, bytes_cuerpo,
	                codigo_estado == 405 ? "Allow: GET, HEAD\r\n" : "",
	                cerrar ? "close" : "keep-alive");
}

// armar_error: respuesta corta de texto para los errores, siempre con
// "Connection: close". A un HEAD se le manda solo la cabecera.
int
armar_error(char *destino, size_t tamano, int codigo_estado,
            int solo_cabecera)
{
	char cuerpo[64];     // "404 Not Found\n"
	int  bytes_cuerpo;   // cuanto ocupa el cuerpo
	int  bytes_cabecera; // cuanto ocupa la cabecera

	bytes_cuerpo = snprintf(cuerpo, sizeof(cuerpo), "%d %s\n",
	                        codigo_estado,
	                        frase_del_codigo(codigo_estado));
	bytes_cabecera = armar_cabecera(destino, tamano, codigo_estado,
	                                "text/plain; charset=utf-8",
	                                bytes_cuerpo, 1);
	if (solo_cabecera)
		return bytes_cabecera;
	return bytes_cabecera + snprintf(destino + bytes_cabecera,
	                                 tamano - bytes_cabecera, "%s",
	                                 cuerpo);
}
