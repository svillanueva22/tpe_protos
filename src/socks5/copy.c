#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>
#include <errno.h>

#include "copy.h"
#include "socks5nio.h"
#include "metrics.h"
#include "selector.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static struct copy *
copy_ptr(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);
    if(key->fd == s->client_fd) return &s->client.copy;
    if(key->fd == s->origin_fd) return &s->orig.copy;
    abort();
}

/** terminó cuando los dos sentidos llegaron a EOF y se entregó todo (shutdown hecho) */
static bool
copy_done(const struct socks5 *s) {
    return s->client.copy.write_closed && s->orig.copy.write_closed;
}

/**
 * El interés de un lado sale de su estado: se lee mientras no haya EOF y quede lugar en
 * rb (si se llena se deja de leer: backpressure) y se escribe mientras haya algo en wb.
 */
static void
copy_update_interest(fd_selector sel, struct copy *c) {
    fd_interest i = OP_NOOP;
    if(!c->read_closed && buffer_can_write(c->rb)) {
        i |= OP_READ;
    }
    if(buffer_can_read(c->wb)) {
        i |= OP_WRITE;
    }
    if(i != c->duplex) {
        c->duplex = i;
        selector_set_interest(sel, *c->fd, i);
    }
}

/**
 * Manda por *c->fd lo que haya en c->wb, sin bloquear. Lo que no entre queda en el buffer
 * y copy_update_interest prende OP_WRITE para terminar cuando el select avise.
 * false si el socket falló.
 */
static bool
copy_send(struct copy *c) {
    size_t   count;
    uint8_t *ptr = buffer_read_ptr(c->wb, &count);
    if(count == 0) {
        return true;
    }
    const ssize_t n = send(*c->fd, ptr, count, MSG_NOSIGNAL);
    if(n < 0) {
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    }
    buffer_read_adv(c->wb, n);
    return true;
}

/** half-close: si el otro lado mandó EOF y ya se entregó todo, se propaga con SHUT_WR */
static void
copy_maybe_shutdown(struct copy *c) {
    if(!c->write_closed && c->other->read_closed && !buffer_can_read(c->wb)) {
        shutdown(*c->fd, SHUT_WR);
        c->write_closed = true;
    }
}

void
copy_arrival(unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5 *s = ATTACHMENT(key);

    s->client.copy = (struct copy) {
        .fd     = &s->client_fd,
        .rb     = &s->read_buffer,
        .wb     = &s->write_buffer,
        .duplex = OP_NOOP,
        .other  = &s->orig.copy,
    };
    s->orig.copy = (struct copy) {
        .fd     = &s->origin_fd,
        .rb     = &s->write_buffer,
        .wb     = &s->read_buffer,
        .duplex = OP_NOOP,
        .other  = &s->client.copy,
    };
    // read_buffer puede traer datos que el cliente mandó pegados al request
    selector_set_interest(key->s, s->client_fd, OP_NOOP);
    selector_set_interest(key->s, s->origin_fd, OP_NOOP);
    copy_update_interest(key->s, &s->client.copy);
    copy_update_interest(key->s, &s->orig.copy);
}

unsigned
copy_read_ready(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);
    struct copy   *d = copy_ptr(key);
    struct copy   *o = d->other;

    size_t   count;
    uint8_t *ptr = buffer_write_ptr(d->rb, &count);
    if(count > 0) {
        const ssize_t n = recv(*d->fd, ptr, count, 0);
        if(n > 0) {
            buffer_write_adv(d->rb, n);
            metrics_bytes(key->fd == s->client_fd ? METRICS_C2O : METRICS_O2C, (size_t) n);
            // se intenta escribir ya en el otro lado, sin esperar otra vuelta del select;
            // solo si queda algo pendiente (escritura parcial o EAGAIN) se espera OP_WRITE
            if(!copy_send(o)) {
                return SOCKS_DONE;
            }
        } else if(n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            d->read_closed = true;
        }
    }
    copy_maybe_shutdown(o);
    copy_update_interest(key->s, d);
    copy_update_interest(key->s, o);

    return copy_done(s) ? SOCKS_DONE : COPY;
}

unsigned
copy_write_ready(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);
    struct copy   *d = copy_ptr(key);

    if(!copy_send(d)) {
        return SOCKS_DONE;
    }
    copy_maybe_shutdown(d);
    // si se vació d->wb, el otro lado (que lee en ese buffer) puede volver a leer
    copy_update_interest(key->s, d);
    copy_update_interest(key->s, d->other);

    return copy_done(s) ? SOCKS_DONE : COPY;
}
