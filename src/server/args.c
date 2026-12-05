#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#include "args.h"
#include "accesslog.h"  // ACCESSLOG_DEFAULT_PATH
#include "mgmt.h"  // MGMT_ADMIN_CRED_MAX

// RFC 1929: ULEN y PLEN ocupan un byte y no pueden ser 0
#define MAX_CREDENTIAL_LEN 255

static unsigned short
port(const char* s)
{
    char* end = 0;
    errno = 0;
    const long sl = strtol(s, &end, 10);

    if (end == s || '\0' != *end
        || ((LONG_MIN == sl || LONG_MAX == sl) && ERANGE == errno)
        || sl < 1 || sl > USHRT_MAX)
    {
        fprintf(stderr, "port should be in the range of 1-65535: %s\n", s);
        exit(1);
    }
    return (unsigned short)sl;
}

static void
user(char* s, struct users* user)
{
    char* p = strchr(s, ':');
    if (p == NULL)
    {
        fprintf(stderr, "password not found for user: %s\n", s);
        exit(1);
    }
    *p = 0;
    p++;

    const size_t ulen = strlen(s);
    const size_t plen = strlen(p);
    if (ulen == 0 || ulen > MAX_CREDENTIAL_LEN
        || plen == 0 || plen > MAX_CREDENTIAL_LEN)
    {
        fprintf(stderr, "user and password must be 1-%d bytes long\n",
                MAX_CREDENTIAL_LEN);
        exit(1);
    }
    user->name = s;
    user->pass = p;
}

// Credenciales del administrador de management (-a). El protocolo las manda en una línea de
// texto separada por espacios ("AUTH <user> <pass>"), por eso no pueden llevar espacios,
// y el largo está acotado para que la línea entre en MGMT_LINE_MAX.
static void
admin(char* s, struct users* admin)
{
    user(s, admin);  // separa user:pass y exige que ninguno esté vacío
    if (strlen(admin->name) > MGMT_ADMIN_CRED_MAX || strlen(admin->pass) > MGMT_ADMIN_CRED_MAX)
    {
        fprintf(stderr, "admin user and password must be 1-%d bytes long\n", MGMT_ADMIN_CRED_MAX);
        exit(1);
    }
    if (strpbrk(admin->name, " \t") != NULL || strpbrk(admin->pass, " \t") != NULL)
    {
        fprintf(stderr, "admin user and password cannot contain spaces\n");
        exit(1);
    }
}

// true si `addr` es una IP literal de loopback (127.0.0.0/8 o ::1)
static bool
is_loopback(const char* addr)
{
    struct in_addr a4;
    struct in6_addr a6;
    if (inet_pton(AF_INET, addr, &a4) == 1)
    {
        return (ntohl(a4.s_addr) & 0xff000000u) == 0x7f000000u;
    }
    if (inet_pton(AF_INET6, addr, &a6) == 1)
    {
        return IN6_IS_ADDR_LOOPBACK(&a6);
    }
    return false;
}

static void
version(void)
{
    // TODO: número de grupo y licencia
    fprintf(stderr, "socks5v version 0.0\n"
            "ITBA Protocolos de Comunicación 2026/2 -- Grupo X\n"
            "AQUI VA LA LICENCIA\n");
}

static void
usage(const char* progname, const int status)
{
    fprintf(stderr,
            "Usage: %s [OPTION]...\n"
            "\n"
            "   -h               Imprime la ayuda y termina.\n"
            "   -A <archivo>     Archivo del access log. Por defecto access.log (en el directorio actual).\n"
            "   -a <name>:<pass> Administrador del servicio de management (sin espacios, hasta %d bytes cada uno).\n"
            "                    Por defecto admin:admin, solo si management escucha en loopback.\n"
            "   -l <SOCKS addr>  Dirección donde servirá el proxy SOCKS. Por defecto 0.0.0.0 y ::.\n"
            "   -L <conf  addr>  Dirección donde servirá el servicio de management. Por defecto 127.0.0.1.\n"
            "   -N               Deshabilita los disectores de credenciales.\n"
            "   -p <SOCKS port>  Puerto entrante conexiones SOCKS. Por defecto 1080.\n"
            "   -P <conf port>   Puerto entrante conexiones configuracion. Por defecto 8080.\n"
            "   -u <name>:<pass> Usuario y contraseña de usuario que puede usar el proxy. Hasta 10.\n"
            "   -v               Imprime información sobre la versión y termina.\n"
            "\n",
            progname, MGMT_ADMIN_CRED_MAX);
    exit(status);
}

void
parse_args(const int argc, char** argv, struct socks5args* args)
{
    memset(args, 0, sizeof(*args)); // sobre todo para setear en null los punteros de users

    args->socks_addr = NULL;
    args->socks_port = 1080;

    args->mng_addr = "127.0.0.1";
    args->mng_port = 8080;

    args->disectors_enabled = true;

    int c;
    args->accesslog_path = ACCESSLOG_DEFAULT_PATH;

    bool admin_given = false;
    while ((c = getopt(argc, argv, "hA:a:l:L:Np:P:u:v")) != -1)
    {
        switch (c)
        {
        case 'h':
            usage(argv[0], 0);
            break;
        case 'A':
            if (optarg[0] == '\0')
            {
                fprintf(stderr, "-A needs a file name\n");
                exit(1);
            }
            args->accesslog_path = optarg;
            break;
        case 'a':
            admin(optarg, &args->admin);
            admin_given = true;
            break;
        case 'l':
            args->socks_addr = optarg;
            break;
        case 'L':
            args->mng_addr = optarg;
            break;
        case 'N':
            args->disectors_enabled = false;
            break;
        case 'p':
            args->socks_port = port(optarg);
            break;
        case 'P':
            args->mng_port = port(optarg);
            break;
        case 'u':
            if (args->nusers >= MAX_USERS)
            {
                fprintf(stderr, "maximum number of command line users reached: %d.\n", MAX_USERS);
                exit(1);
            }
            user(optarg, args->users + args->nusers);
            for (int i = 0; i < args->nusers; i++)
            {
                if (strcmp(args->users[i].name, args->users[args->nusers].name) == 0)
                {
                    fprintf(stderr, "duplicated user: %s\n", args->users[i].name);
                    exit(1);
                }
            }
            args->nusers++;
            break;
        case 'v':
            version();
            exit(0);
        default:
            // getopt ya imprimió el error
            usage(argv[0], 1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "argument not accepted: ");
        while (optind < argc)
        {
            fprintf(stderr, "%s ", argv[optind++]);
        }
        fprintf(stderr, "\n");
        exit(1);
    }

    // Sin -a solo se acepta el admin por defecto si management no es alcanzable desde la red:
    // una credencial conocida (admin:admin) expuesta en otra interfaz sería un hueco (D8).
    if (!admin_given)
    {
        if (!is_loopback(args->mng_addr))
        {
            fprintf(stderr, "management escucha en %s, que no es loopback: hay que pasar -a <name>:<pass>\n",
                    args->mng_addr);
            exit(1);
        }
        args->admin.name = "admin";
        args->admin.pass = "admin";
        args->admin_is_default = true;
    }
}
