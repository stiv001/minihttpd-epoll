// http.h - leer peticiones HTTP y armar respuestas

#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>

#define TAMANO_MAXIMO_PETICION 4096 // bytes que puede tener una peticion

// las partes de una peticion, ya separadas
struct peticion {
	char metodo[8];             // GET, HEAD, ...
	char ruta[1024];            // lo que se pide, ya sin ?consulta ni %20
	char version[16];           // HTTP/1.1
	char host[256];             // header Host
	char conexion[32];          // header Connection
	char programa_cliente[256]; // header User-Agent (curl, navegador...)
	int  cerrar;                // 1 = cerrar despues de responder
};

int leer_peticion(const char *texto_recibido, struct peticion *peticion);
int armar_cabecera(char *destino, size_t tamano, int codigo_estado,
                   const char *tipo_contenido, long bytes_cuerpo, int cerrar);
int armar_error(char *destino, size_t tamano, int codigo_estado,
                int solo_cabecera);

#endif
