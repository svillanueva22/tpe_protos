#ifndef CONNECTING_H_mN3pR8vK1qWxLz6TbYc5JeHd
#define CONNECTING_H_mN3pR8vK1qWxLz6TbYc5JeHd

#include "selector.h"

unsigned connecting_start(struct selector_key *key);
unsigned connecting_try_next(struct selector_key *key);
unsigned connecting_write_ready(struct selector_key *key);

/**
 * El connect() en curso superó connect_timeout_s: se lo trata como un fallo ETIMEDOUT
 * (cierra ese socket, prueba la siguiente dirección o responde REP 0x06). Lo llama el barrido
 * de timeouts de socks5nio.c con `key->fd` = fd del cliente. Retorna el próximo estado.
 */
unsigned connecting_timeout(struct selector_key *key);

#endif
