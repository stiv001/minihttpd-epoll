// mime.c - tipo_mime

#include <string.h>
#include <strings.h>

#include "mime.h"

// extension y su tipo de contenido
static const char *const tabla_mime[][2] = {
	{".html", "text/html; charset=utf-8"},
	{".css",  "text/css; charset=utf-8"},
	{".js",   "text/javascript; charset=utf-8"},
	{".txt",  "text/plain; charset=utf-8"},
	{".json", "application/json"},
	{".png",  "image/png"},
	{".jpg",  "image/jpeg"},
	{".jpeg", "image/jpeg"},
	{".gif",  "image/gif"},
	{".svg",  "image/svg+xml"},
	{".ico",  "image/x-icon"},
	{".pdf",  "application/pdf"},
};

#define CANTIDAD_TIPOS (sizeof(tabla_mime) / sizeof(tabla_mime[0]))

// tipo_mime: busca la extension de la ruta en la tabla y devuelve
// su tipo. Si no esta, devuelve el tipo para datos desconocidos.
const char *
tipo_mime(const char *ruta)
{
	const char *extension; // desde el ultimo punto, ej: ".css"
	size_t      i;

	extension = strrchr(ruta, '.');
	if (extension != NULL)
		for (i = 0; i < CANTIDAD_TIPOS; i++)
			if (strcasecmp(extension, tabla_mime[i][0]) == 0)
				return tabla_mime[i][1];
	return "application/octet-stream";
}
