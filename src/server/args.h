#ifndef ARGS_H_kFlmYm1tW9p5npzDr2opQJ9jM8
#define ARGS_H_kFlmYm1tW9p5npzDr2opQJ9jM8

#include <stdbool.h>

#define MAX_USERS 10

struct users
{
    char* name;
    char* pass;
};

struct socks5args
{
    // NULL: escuchar en 0.0.0.0 y en ::
    char* socks_addr;
    unsigned short socks_port;

    char* mng_addr;
    unsigned short mng_port;

    bool disectors_enabled;

    struct users users[MAX_USERS];
    int nusers;

    // Administrador del protocolo de management (opción -a). Si no se pasó y management
    // escucha en loopback, parse_args deja admin:admin y admin_is_default = true.
    struct users admin;
    bool admin_is_default;

    // Archivo del access log (opción -A). Por defecto ACCESSLOG_DEFAULT_PATH.
    char* accesslog_path;
};

/**
 * Interpreta la linea de comandos (argc, argv) llenando
 * args con defaults o la seleccion humana. Puede cortar
 * la ejecución.
 */
void
parse_args(const int argc, char** argv, struct socks5args* args);

#endif
