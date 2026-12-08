#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <errno.h>
#include <signal.h>

#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>

#include "accesslog.h"
#include "args.h"
#include "config.h"
#include "logger.h"
#include "metrics.h"
#include "mgmt.h"
#include "netutils.h"
#include "selector.h"
#include "socks5nio.h"
#include "users.h"

// Apagado ordenado: la primera SIGINT/SIGTERM cierra los sockets pasivos y espera a que
// terminen las conexiones SOCKS activas; la segunda fuerza la salida inmediata.
static volatile sig_atomic_t signals_received = 0;

static void
sigterm_handler(const int signal) {
    (void) signal;
    if (signals_received < 2) {
        signals_received = signals_received + 1;
    }
}

// Sockets pasivos (SOCKS IPv4/IPv6 y management), para dejar de aceptar al apagar.
#define MAX_PASSIVE 3
static int      passive_fds[MAX_PASSIVE];
static unsigned passive_n = 0;

static void
passive_close(struct selector_key *key) {
    close(key->fd);
}

static int
passive_socket(const char *addr, const unsigned short port) {
    char service[6];
    snprintf(service, sizeof(service), "%hu", port);

    // AI_NUMERICHOST: solo acepta IPs literales, así getaddrinfo no consulta DNS
    struct addrinfo hints = {
        .ai_family   = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_flags    = AI_PASSIVE | AI_NUMERICHOST,
    };
    struct addrinfo *res = NULL;
    const int gai = getaddrinfo(addr, service, &hints, &res);
    if (gai != 0) {
        LOG(ERROR, "dirección inválida %s: %s", addr, gai_strerror(gai));
        return -1;
    }

    const char *err = NULL;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        err = "socket";
        goto finally;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){ 1 }, sizeof(int));
    // sin esto, en Linux :: también toma IPv4 y el bind de 0.0.0.0 al mismo puerto falla
    if (res->ai_family == AF_INET6) {
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &(int){ 1 }, sizeof(int));
    }
    if (bind(fd, res->ai_addr, res->ai_addrlen) < 0) {
        err = "bind";
    } else if (listen(fd, SOMAXCONN) < 0) {
        err = "listen";
    } else if (selector_fd_set_nio(fd) == -1) {
        err = "O_NONBLOCK";
    }

finally:
    if (err != NULL) {
        LOG(ERROR, "%s %s:%s: %s", err, addr, service, strerror(errno));
        if (fd >= 0) {
            close(fd);
        }
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static bool
listen_on(fd_selector selector, const char *addr, const unsigned short port, const char *name,
          const struct fd_handler *handler) {
    const int fd = passive_socket(addr, port);
    if (fd < 0) {
        return false;
    }
    const selector_status ss = selector_register(selector, fd, handler, OP_READ, (void *) name);
    if (ss != SELECTOR_SUCCESS) {
        LOG(ERROR, "registrando %s:%hu: %s", addr, port, selector_error(ss));
        close(fd);
        return false;
    }
    if (passive_n < MAX_PASSIVE) {
        passive_fds[passive_n++] = fd;
    }
    LOG(INFO, "%s escuchando en %s:%hu", name, addr, port);
    return true;
}

// Desregistra los sockets pasivos (passive_close los cierra): no entran conexiones nuevas.
static void
stop_listening(fd_selector selector) {
    for (unsigned i = 0; i < passive_n; i++) {
        selector_unregister_fd(selector, passive_fds[i]);
    }
    passive_n = 0;
}

int
main(const int argc, char **argv) {
    struct socks5args args;
    parse_args(argc, argv, &args);

    // Estado global: tiene que estar inicializado antes de aceptar la primera conexión
    config_init(args.disectors_enabled);
    users_init();
    metrics_init();
    mgmt_init(args.admin.name, args.admin.pass);
    if (args.admin_is_default) {
        LOG(ERROR, "management usa el administrador por defecto (admin:admin): "
                   "pasá -a <name>:<pass> para cambiarlo");
    }
    for (int i = 0; i < args.nusers; i++) {
        const users_status us = users_add(args.users[i].name, args.users[i].pass);
        if (us != USERS_OK) {
            LOG(ERROR, "usuario '%s' inválido o repetido, no se da de alta", args.users[i].name);
            return 1;
        }
    }

    // no tenemos nada que leer de stdin y ahorramos un fd
    close(0);

    int ret = 0;
    fd_selector selector = NULL;

    if (!accesslog_init(args.accesslog_path)) {
        LOG(ERROR, "abriendo el access log %s: %s", args.accesslog_path, strerror(errno));
        return 1;
    }

    struct sigaction sa = { .sa_handler = sigterm_handler };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT,  &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    const struct selector_init conf = {
        .signal = SIGALRM,
        .select_timeout = {
            .tv_sec  = 1,  // despierta al menos 1 vez por segundo para el barrido de timeouts (D10)
            .tv_nsec = 0,
        },
    };
    selector_status ss = selector_init(&conf);
    if (ss != SELECTOR_SUCCESS) {
        LOG(ERROR, "inicializando selector: %s", strerror(errno));
        ret = 2;
        goto finally;
    }

    selector = selector_new(1024);
    if (selector == NULL) {
        LOG(ERROR, "creando selector: %s", strerror(errno));
        ret = 2;
        goto finally;
    }

    static const struct fd_handler socks_handler = {
        .handle_read  = socksv5_passive_accept,
        .handle_close = passive_close,
    };
    static const struct fd_handler mng_handler = {
        .handle_read  = mgmt_passive_accept,
        .handle_close = passive_close,
    };

    // Con la dirección por defecto alcanza con que levante una de las dos familias
    int socks_listening = 0;
    if (args.socks_addr == NULL) {
        socks_listening += listen_on(selector, "0.0.0.0", args.socks_port, "SOCKS", &socks_handler);
        socks_listening += listen_on(selector, "::",      args.socks_port, "SOCKS", &socks_handler);
    } else {
        socks_listening += listen_on(selector, args.socks_addr, args.socks_port, "SOCKS", &socks_handler);
    }
    if (socks_listening == 0 || !listen_on(selector, args.mng_addr, args.mng_port, "management", &mng_handler)) {
        ret = 1;
        goto finally;
    }

    bool draining = false;
    while (signals_received < 2) {
        if (signals_received == 1 && !draining) {
            draining = true;
            stop_listening(selector);
            LOG(INFO, "apagando: no se aceptan conexiones nuevas; esperando a %u conexiones "
                      "activas (otra señal fuerza la salida)", socksv5_active_count());
        }
        // Las sesiones de management abiertas no frenan el apagado: son interactivas y
        // podrían retenerlo indefinidamente. Las cierra selector_destroy más abajo.
        if (draining && socksv5_active_count() == 0) {
            break;
        }
        ss = selector_select(selector);
        if (ss != SELECTOR_SUCCESS) {
            LOG(ERROR, "sirviendo: %s", ss == SELECTOR_IO ? strerror(errno) : selector_error(ss));
            ret = 2;
            break;
        }
        // una vez por vuelta del selector (D1): a lo sumo un write() por vuelta
        accesslog_flush();
        // timeouts de connect e inactividad (D10); hace trabajo a lo sumo una vez por segundo
        socksv5_check_timeouts(selector);
    }
    LOG(INFO, "cerrando");

finally:
    // destruir el selector cierra los sockets pasivos (passive_close)
    if (selector != NULL) {
        selector_destroy(selector);
    }
    selector_close();
    socksv5_pool_destroy();
    mgmt_pool_destroy();
    accesslog_close();
    return ret;
}
