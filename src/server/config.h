#ifndef CONFIG_H_
#define CONFIG_H_

/**
 * config.h -- configuración en runtime del servidor.
 *
 * La modifica la Parte D desde el protocolo de management, sin reiniciar. Los demás la
 * leen con config_get(). Para que un cambio se aplique, quien lee tiene que consultar
 * el valor cada vez que lo necesita y no cachearlo.
 *
 * Qué aplica cada cambio:
 *   - buffer_size       : solo a las conexiones que se acepten DESPUÉS del cambio.
 *   - connect_timeout_s : a los connect() que se inicien después del cambio.
 *   - idle_timeout_s    : a las conexiones nuevas; 0 = sin timeout de inactividad.
 *   - sniffer_enabled   : de inmediato, al próximo dato que pase por COPY.
 *   - log_level         : de inmediato (cambia el nivel global de logger.h).
 */

#include <stdbool.h>
#include <stddef.h>

#include "logger.h"

/** Valores por defecto. */
#define CONFIG_DEFAULT_BUFFER_SIZE       4096
#define CONFIG_DEFAULT_CONNECT_TIMEOUT_S 10
#define CONFIG_DEFAULT_IDLE_TIMEOUT_S    300

/** Rangos válidos (los setters rechazan lo que quede afuera). */
#define CONFIG_BUFFER_SIZE_MIN       512
#define CONFIG_BUFFER_SIZE_MAX       (1024 * 1024)
#define CONFIG_CONNECT_TIMEOUT_MIN_S 1
#define CONFIG_CONNECT_TIMEOUT_MAX_S 300
#define CONFIG_IDLE_TIMEOUT_MAX_S    86400

struct config {
    size_t       buffer_size;        // bytes de cada buffer de COPY (uno por sentido)
    unsigned     connect_timeout_s;  // segundos para completar el connect al origen
    unsigned     idle_timeout_s;     // segundos sin tráfico antes de cortar; 0 = nunca
    bool         sniffer_enabled;    // disector de credenciales (POP3)
    LOG_LEVEL    log_level;          // nivel mínimo del logger de debug
};

/**
 * Carga los valores por defecto. `sniffer_enabled` viene de la línea de comandos
 * (`-N` lo deja en false). Llamar una vez al arrancar (y desde los tests).
 */
void config_init(bool sniffer_enabled);

/** Configuración vigente. Solo lectura: para cambiarla usar los config_set_*. */
const struct config *config_get(void);

/** Los setters devuelven false (y no cambian nada) si el valor está fuera de rango. */
bool config_set_buffer_size(size_t bytes);
bool config_set_connect_timeout(unsigned seconds);
bool config_set_idle_timeout(unsigned seconds);
void config_set_sniffer(bool enabled);
bool config_set_log_level(LOG_LEVEL level);

/**
 * API de texto para el protocolo de management (decisión D6 en docs/decisiones-parte-c.md).
 * La tabla de claves, el formato de los valores y la validación de rangos viven acá, así
 * management solo reenvía lo que escribió el administrador.
 *
 * Claves (en minúsculas) y valores:
 *   buffer_size      bytes, entero en [CONFIG_BUFFER_SIZE_MIN, CONFIG_BUFFER_SIZE_MAX]
 *   connect_timeout  segundos, entero en [CONFIG_CONNECT_TIMEOUT_MIN_S, CONFIG_CONNECT_TIMEOUT_MAX_S]
 *   idle_timeout     segundos, entero en [0, CONFIG_IDLE_TIMEOUT_MAX_S]; 0 = sin timeout
 *   sniffer          on | off
 *   log_level        DEBUG | INFO | ERROR | FATAL
 *
 * Los enteros son solo dígitos decimales (sin signo, espacios ni basura al final). Los
 * valores on/off y los niveles de log no distinguen mayúsculas de minúsculas.
 */
typedef enum {
    CONFIG_STR_OK = 0,
    CONFIG_STR_NOT_FOUND,  // la clave no existe
    CONFIG_STR_INVALID,    // el valor no se entiende o está fuera de rango (no cambia nada)
} config_status;

/**
 * Escribe en `out` el valor actual de `key` como texto, terminado en '\0'.
 * @return CONFIG_STR_NOT_FOUND si la clave no existe; CONFIG_STR_INVALID si `outlen` no
 *         alcanza (nunca pasa con un buffer de 32 bytes o más).
 */
config_status config_get_str(const char *key, char *out, size_t outlen);

/** Cambia `key` a `value` (texto) validando el rango. Si falla no modifica nada. */
config_status config_set_str(const char *key, const char *value);

#endif
