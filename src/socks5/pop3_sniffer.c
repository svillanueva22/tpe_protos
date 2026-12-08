/**
 * pop3_sniffer.c -- disector de credenciales POP3 (requerimiento 9, decisión D12 en
 * docs/decisiones-parte-c.md). Ver pop3_sniffer.h para el diseño y las limitaciones.
 */
#include <ctype.h>
#include <stdint.h>
#include <string.h>

#include "accesslog.h"
#include "config.h"
#include "pop3_sniffer.h"

// Estados internos del parser. Se guardan en `s->state` (declarado `int` en el header,
// que es el contrato visible desde fuera de este archivo).
enum pop3_sniffer_state {
    POP3_WAIT_USER = 0,  // acumulando C2S, buscando una línea "USER <nombre>"
    POP3_WAIT_PASS,      // ya hay usuario; acumulando C2S, buscando "PASS <clave>"
    POP3_WAIT_CONFIRM,   // ya hay usuario y clave; acumulando S2C, esperando "+OK"/"-ERR"
};

// Línea más larga que `s->line`: se usa como centinela para descartarla sin interpretarla
// (en vez de agregar un campo booleano más a la struct).
#define LINE_OVERFLOW ((size_t) -1)

// Copia `src` a `dst` truncando; deja siempre un '\0' final.
static void
copy_trunc(char *dst, const size_t dstlen, const char *src) {
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    const size_t n = strlen(src) < dstlen - 1 ? strlen(src) : dstlen - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

bool
pop3_sniffer_applies(const uint16_t dest_port) {
    return config_get()->sniffer_enabled && dest_port == POP3_SNIFFER_PORT;
}

void
pop3_sniffer_init(struct pop3_sniffer *s, const char *proxy_user,
                  const char *dest, const uint16_t dest_port) {
    memset(s, 0, sizeof(*s));
    s->active = true;
    s->state  = POP3_WAIT_USER;
    s->dest_port = dest_port;
    copy_trunc(s->proxy_user, sizeof(s->proxy_user), proxy_user);
    copy_trunc(s->dest, sizeof(s->dest), dest);
}

// true si `line` (de `len` bytes, puede no estar en minúsculas) empieza con `prefix`
// (siempre en mayúsculas) sin distinguir mayúsculas/minúsculas, como permite RFC 1939
// para los comandos.
static bool
starts_with_ci(const char *line, const size_t len, const char *prefix) {
    const size_t plen = strlen(prefix);
    if (len == LINE_OVERFLOW || len < plen) {
        return false;
    }
    for (size_t i = 0; i < plen; i++) {
        if (tolower((unsigned char) line[i]) != tolower((unsigned char) prefix[i])) {
            return false;
        }
    }
    return true;
}

// Procesa una línea completa (sin el '\r\n', ya con '\0' final salvo que haya
// desbordado). Decide la transición según el estado actual.
static void
handle_line(struct pop3_sniffer *s, const size_t len) {
    switch (s->state) {
    case POP3_WAIT_USER:
        // Antes de autenticarse el cliente puede mandar otros comandos (CAPA, APOP, …):
        // se ignoran y se sigue esperando un USER.
        if (starts_with_ci(s->line, len, "USER ")) {
            copy_trunc(s->pop3_user, sizeof(s->pop3_user), s->line + 5);
            s->state = POP3_WAIT_PASS;
        }
        break;

    case POP3_WAIT_PASS:
        if (starts_with_ci(s->line, len, "PASS ")) {
            copy_trunc(s->pop3_pass, sizeof(s->pop3_pass), s->line + 5);
            s->state = POP3_WAIT_CONFIRM;
        } else if (starts_with_ci(s->line, len, "USER ")) {
            // el cliente mandó otro USER sin mandar PASS: se sigue con el nuevo usuario.
            copy_trunc(s->pop3_user, sizeof(s->pop3_user), s->line + 5);
        } else {
            // cualquier otro comando: se abandona el intento, vuelve a esperar un USER.
            s->state = POP3_WAIT_USER;
        }
        break;

    case POP3_WAIT_CONFIRM:
        // Solo un '+OK' confirma la credencial (requerimiento 9): recién ahí se loguea.
        if (starts_with_ci(s->line, len, "+OK")) {
            accesslog_pop3_capture(s->proxy_user, s->dest, s->dest_port,
                                   s->pop3_user, s->pop3_pass);
        }
        // '-ERR' (login rechazado) o cualquier otra respuesta: se descarta la contraseña
        // capturada y se vuelve a esperar un USER, por si el cliente reintenta.
        s->pop3_pass[0] = '\0';
        s->state = POP3_WAIT_USER;
        break;
    }
}

void
pop3_sniffer_feed(struct pop3_sniffer *s, const uint8_t *ptr, const size_t n,
                  const enum pop3_dir dir) {
    if (!s->active) {
        return;
    }
    // Mientras espera la confirmación mira el sentido servidor -> cliente; antes, el
    // sentido cliente -> servidor (ver el comentario de diseño en pop3_sniffer.h).
    const enum pop3_dir expected = (s->state == POP3_WAIT_CONFIRM) ? POP3_S2C : POP3_C2S;
    if (dir != expected) {
        return;
    }

    for (size_t i = 0; i < n; i++) {
        const uint8_t b = ptr[i];
        if (b == '\n') {
            if (s->line_len != LINE_OVERFLOW) {
                s->line[s->line_len] = '\0';
            }
            handle_line(s, s->line_len);
            s->line_len = 0;
        } else if (b != '\r') {  // el '\r' de la terminación CRLF no forma parte del contenido
            if (s->line_len != LINE_OVERFLOW && s->line_len + 1 < sizeof(s->line)) {
                s->line[s->line_len++] = (char) b;
            } else {
                s->line_len = LINE_OVERFLOW;  // línea más larga que el buffer: se descarta
            }
        }
    }
}
