#ifndef MGMT_H_
#define MGMT_H_

#include <stddef.h>

#include "selector.h"

/**
 * Handler de aceptación para el socket pasivo del servicio de management.
 * Se registra con selector_register() sobre el fd que queda en LISTEN
 * del puerto de management (análogo a socksv5_passive_accept de SOCKS).
 */
void mgmt_passive_accept(struct selector_key *key);

/**
 * Libera todos los recursos del pool de conexiones de management.
 * Se llama al cerrar el servidor (SIGINT/SIGTERM), antes de salir.
 */
void mgmt_pool_destroy(void);

/**
 * Largo maximo, en bytes, del usuario y de la contrasena del administrador. El comando
 * "AUTH <user> <pass>" viaja en una linea de MGMT_LINE_MAX (256) bytes, sin espacios
 * dentro de los campos: con 100 + 100 + "AUTH  " sobra margen. Lo valida args.c.
 */
#define MGMT_ADMIN_CRED_MAX 100

/**
 * Define las credenciales del administrador (strings terminados en '\0', de hasta
 * MGMT_ADMIN_CRED_MAX bytes). Llamar antes de aceptar la primera conexion de management.
 */
void mgmt_init(const char *admin_user, const char *admin_pass);

/**
 * Arma en `out` el cuerpo de la respuesta de METRICS (lineas `clave=valor` separadas por
 * '\n') a partir de metrics_get(). Esta expuesta para poder testearla sin abrir sockets.
 * Si `outcap` no alcanza, el texto queda cortado en una linea completa.
 */
void mgmt_format_metrics(char *out, size_t outcap);

#endif
