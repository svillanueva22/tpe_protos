#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "accesslog.h"

// RFC 1929 limita el usuario a 255 bytes y RFC 1928 el FQDN a 255: entran enteros.
#define USER_BUF 256
#define DEST_BUF 256
// "[" + IPv6 (hasta 45) + "]:" + puerto (5) + '\0'
#define ADDR_BUF 64
// Buffer de stdio del archivo: las líneas se juntan acá y se vuelcan en accesslog_flush().
#define FILE_BUF_SIZE (16 * 1024)

// Línea completa antes de ir al archivo: entra el peor caso (pop3_capture con 4 campos de 255).
#define LINE_BUF 2048

static FILE *out = NULL;
static bool  owns_file = false;  // true si hay que fclose() (no es stdout)
static char  file_buf[FILE_BUF_SIZE];

// Últimas líneas en memoria para el comando ACCESSLOG de management. Arreglo circular:
// ring_next es dónde va la próxima y ring_count cuántas hay (hasta ACCESSLOG_RING_LINES).
static char   ring[ACCESSLOG_RING_LINES][ACCESSLOG_LINE_MAX];
static size_t ring_next  = 0;
static size_t ring_count = 0;

// Toda línea del log pasa por acá: va al buffer del archivo y a las últimas en memoria.
// `line` va sin '\n'. En memoria se trunca a ACCESSLOG_LINE_MAX - 1 terminando en "...".
static void
emit(const char *line) {
    fprintf(out, "%s\n", line);

    char *slot = ring[ring_next];
    const size_t len = strlen(line);
    if (len < ACCESSLOG_LINE_MAX) {
        memcpy(slot, line, len + 1);
    } else {
        memcpy(slot, line, ACCESSLOG_LINE_MAX - 4);
        memcpy(slot + ACCESSLOG_LINE_MAX - 4, "...", 4);
    }
    ring_next = (ring_next + 1) % ACCESSLOG_RING_LINES;
    if (ring_count < ACCESSLOG_RING_LINES) {
        ring_count++;
    }
}

size_t
accesslog_recent_count(void) {
    return ring_count;
}

const char *
accesslog_recent_at(const size_t i) {
    if (i >= ring_count) {
        return NULL;
    }
    // la más vieja está ring_count lugares antes de ring_next
    return ring[(ring_next + ACCESSLOG_RING_LINES - ring_count + i) % ACCESSLOG_RING_LINES];
}

bool
accesslog_init(const char *path) {
    accesslog_close();
    ring_next = ring_count = 0;
    if (path == NULL) {
        out = stdout;
        owns_file = false;
        return true;
    }
    out = fopen(path, "a");
    if (out == NULL) {
        return false;
    }
    // Totalmente bufferizado: write() al archivo solo cuando se llena o en accesslog_flush().
    setvbuf(out, file_buf, _IOFBF, sizeof(file_buf));
    owns_file = true;
    return true;
}

void
accesslog_flush(void) {
    if (out != NULL) {
        fflush(out);
    }
}

void
accesslog_close(void) {
    if (out != NULL) {
        fflush(out);
        if (owns_file) {
            fclose(out);
        }
    }
    out = NULL;
    owns_file = false;
}

// Copia hasta `srclen` bytes de `src` a `dst` (truncando a dstlen - 1) reemplazando
// espacios, '\0' y demás caracteres de control por '_'. Deja siempre un '\0' final.
static void
sanitize_n(char *dst, const size_t dstlen, const char *src, const size_t srclen) {
    size_t i = 0;
    for (; src != NULL && i < srclen && i + 1 < dstlen; i++) {
        const unsigned char c = (unsigned char) src[i];
        dst[i] = (c <= 0x20 || c == 0x7f) ? '_' : (char) c;
    }
    dst[i] = '\0';
}

// Igual, para un string terminado en '\0' (o NULL).
static void
sanitize(char *dst, const size_t dstlen, const char *src) {
    sanitize_n(dst, dstlen, src, src == NULL ? 0 : strlen(src));
}

static const char *
atyp_name(const uint8_t atyp) {
    switch (atyp) {
        case SOCKS_ATYP_IPV4:   return "ipv4";
        case SOCKS_ATYP_DOMAIN: return "fqdn";
        case SOCKS_ATYP_IPV6:   return "ipv6";
        default:                return "unknown";
    }
}

// Destino pedido como texto, sin corchetes ni puerto: el FQDN o la IP literal.
// Si el ATYP no se conoce deja "" (el que llama lo muestra como "-").
static void
request_dest_text(char *dst, const size_t dstlen, const struct request *req) {
    dst[0] = '\0';
    switch (req->atyp) {
        case SOCKS_ATYP_IPV4:
            inet_ntop(AF_INET, &req->dest.ipv4, dst, (socklen_t) dstlen);
            break;
        case SOCKS_ATYP_IPV6:
            inet_ntop(AF_INET6, &req->dest.ipv6, dst, (socklen_t) dstlen);
            break;
        case SOCKS_ATYP_DOMAIN:
            {
                // el parser lo deja terminado en '\0'; memchr acota por si acaso
                // (strnlen no está en POSIX.1-2001, que es lo que pide el Makefile)
                const char *nul = memchr(req->dest.fqdn, '\0', sizeof(req->dest.fqdn));
                const size_t len = nul == NULL ? SOCKS_FQDN_MAX_LEN : (size_t) (nul - req->dest.fqdn);
                sanitize_n(dst, dstlen, req->dest.fqdn, len);
            }
            break;
        default:
            break;
    }
}

// ISO-8601 en UTC: 2026-11-26T22:42:31Z
static void
format_when(char *dst, const size_t dstlen) {
    const time_t now = time(NULL);
    struct tm tm;
    if (gmtime_r(&now, &tm) == NULL || strftime(dst, dstlen, "%Y-%m-%dT%H:%M:%SZ", &tm) == 0) {
        snprintf(dst, dstlen, "-");
    }
}

// "host:puerto"; una IPv6 va entre corchetes ("[::1]:5000") para que no se confunda con el puerto.
static void
format_hostport(char *dst, const size_t dstlen, const char *host, const bool ipv6, const unsigned port) {
    snprintf(dst, dstlen, ipv6 ? "[%s]:%u" : "%s:%u", host, port);
}

// Solo la IP, sin puerto ni corchetes ("-" si no hay o la familia no es IP).
static void
format_ip(char *dst, const size_t dstlen, const struct sockaddr *addr) {
    if (addr != NULL && addr->sa_family == AF_INET
        && inet_ntop(AF_INET, &((const struct sockaddr_in *) addr)->sin_addr, dst, (socklen_t) dstlen) != NULL) {
        return;
    }
    if (addr != NULL && addr->sa_family == AF_INET6
        && inet_ntop(AF_INET6, &((const struct sockaddr_in6 *) addr)->sin6_addr, dst, (socklen_t) dstlen) != NULL) {
        return;
    }
    snprintf(dst, dstlen, "-");
}

static void
format_client(char *dst, const size_t dstlen, const struct sockaddr *client) {
    char ip[INET6_ADDRSTRLEN];
    if (client != NULL && client->sa_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *) client;
        if (inet_ntop(AF_INET, &a->sin_addr, ip, sizeof(ip)) != NULL) {
            format_hostport(dst, dstlen, ip, false, ntohs(a->sin_port));
            return;
        }
    } else if (client != NULL && client->sa_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *) client;
        if (inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof(ip)) != NULL) {
            format_hostport(dst, dstlen, ip, true, ntohs(a->sin6_port));
            return;
        }
    }
    snprintf(dst, dstlen, "-");
}

void
accesslog_write(const char *user, const struct sockaddr *client,
                const struct request *req, const struct sockaddr *dest_ip,
                const enum socks_reply rep) {
    if (out == NULL || req == NULL) {
        return;
    }

    char when[32];
    format_when(when, sizeof(when));

    char who[USER_BUF];
    sanitize(who, sizeof(who), user);
    if (who[0] == '\0') {
        snprintf(who, sizeof(who), "-");
    }

    char cli[ADDR_BUF];
    format_client(cli, sizeof(cli), client);

    char host[DEST_BUF];  // un FQDN de 255 bytes entra entero
    request_dest_text(host, sizeof(host), req);
    const bool known = host[0] != '\0';
    if (!known) {
        snprintf(host, sizeof(host), "-");
    }
    // dest_port viene en network byte order, tal como lo deja el parser
    const unsigned port = known ? ntohs(req->dest_port) : 0;
    char dst[DEST_BUF + 8];
    format_hostport(dst, sizeof(dst), host, req->atyp == SOCKS_ATYP_IPV6, port);

    char ip[INET6_ADDRSTRLEN];
    format_ip(ip, sizeof(ip), dest_ip);

    // Sin fflush acá: la línea queda en el buffer hasta accesslog_flush() (una vez por
    // vuelta del selector) o hasta que el buffer se llene. Así no hay un write() por request.
    char line[LINE_BUF];
    snprintf(line, sizeof(line), "%s event=request user=%s client=%s atyp=%s dest=%s ip=%s rep=0x%02x",
             when, who, cli, atyp_name(req->atyp), dst, ip, (unsigned) rep);
    emit(line);
}

void
accesslog_auth_fail(const struct sockaddr *client, const char *user, const size_t ulen) {
    if (out == NULL) {
        return;
    }

    char when[32];
    format_when(when, sizeof(when));

    // El usuario lo manda un cliente sin autenticar: se trunca a USER_BUF y se limpia.
    // La contraseña NO se recibe ni se loguea.
    char who[USER_BUF];
    sanitize_n(who, sizeof(who), user, ulen);
    if (who[0] == '\0') {
        snprintf(who, sizeof(who), "-");
    }

    char cli[ADDR_BUF];
    format_client(cli, sizeof(cli), client);

    char line[LINE_BUF];
    snprintf(line, sizeof(line), "%s event=auth_fail user=%s client=%s", when, who, cli);
    emit(line);
}

void
accesslog_pop3_capture(const char *proxy_user, const char *dest, const uint16_t dest_port,
                       const char *pop3_user, const char *pop3_pass) {
    if (out == NULL) {
        return;
    }

    char when[32];
    format_when(when, sizeof(when));

    char who[USER_BUF];
    sanitize(who, sizeof(who), proxy_user);
    if (who[0] == '\0') {
        snprintf(who, sizeof(who), "-");
    }

    char d[DEST_BUF];
    sanitize(d, sizeof(d), dest);
    if (d[0] == '\0') {
        snprintf(d, sizeof(d), "-");
    }

    char pu[USER_BUF];
    sanitize(pu, sizeof(pu), pop3_user);

    char pp[USER_BUF];
    sanitize(pp, sizeof(pp), pop3_pass);

    char line[LINE_BUF];
    snprintf(line, sizeof(line), "%s event=pop3_capture user=%s dest=%s:%u pop3_user=%s pop3_pass=%s",
             when, who, d, (unsigned) dest_port, pu, pp);
    emit(line);
}
