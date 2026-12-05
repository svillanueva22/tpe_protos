#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>  // strcasecmp

#include "config.h"

static struct config cfg;

void
config_init(const bool sniffer_enabled) {
    cfg.buffer_size       = CONFIG_DEFAULT_BUFFER_SIZE;
    cfg.connect_timeout_s = CONFIG_DEFAULT_CONNECT_TIMEOUT_S;
    cfg.idle_timeout_s    = CONFIG_DEFAULT_IDLE_TIMEOUT_S;
    cfg.sniffer_enabled   = sniffer_enabled;
    cfg.log_level         = current_level;
}

const struct config *
config_get(void) {
    return &cfg;
}

bool
config_set_buffer_size(const size_t bytes) {
    if (bytes < CONFIG_BUFFER_SIZE_MIN || bytes > CONFIG_BUFFER_SIZE_MAX) {
        return false;
    }
    cfg.buffer_size = bytes;
    return true;
}

bool
config_set_connect_timeout(const unsigned seconds) {
    if (seconds < CONFIG_CONNECT_TIMEOUT_MIN_S || seconds > CONFIG_CONNECT_TIMEOUT_MAX_S) {
        return false;
    }
    cfg.connect_timeout_s = seconds;
    return true;
}

bool
config_set_idle_timeout(const unsigned seconds) {
    if (seconds > CONFIG_IDLE_TIMEOUT_MAX_S) {
        return false;
    }
    cfg.idle_timeout_s = seconds;
    return true;
}

void
config_set_sniffer(const bool enabled) {
    cfg.sniffer_enabled = enabled;
}

bool
config_set_log_level(const LOG_LEVEL level) {
    if (level < DEBUG || level > FATAL) {
        return false;
    }
    setLogLevel(level);
    cfg.log_level = level;
    return true;
}

////////////////////////////////////////////////////////////////////////////////
// API de texto (management)
////////////////////////////////////////////////////////////////////////////////

// Entero decimal sin signo: solo dígitos, sin espacios ni basura, sin desborde.
static bool
parse_uint(const char *s, unsigned long *out) {
    if (s == NULL || s[0] < '0' || s[0] > '9') {  // descarta "", "-1", "+1" y " 1" (strtoul los aceptaría)
        return false;
    }
    char *end = NULL;
    errno = 0;
    const unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || *end != '\0') {
        return false;
    }
    *out = v;
    return true;
}

static config_status
status_of(const bool ok) {
    return ok ? CONFIG_STR_OK : CONFIG_STR_INVALID;
}

config_status
config_get_str(const char *key, char *out, const size_t outlen) {
    if (key == NULL || out == NULL || outlen == 0) {
        return CONFIG_STR_INVALID;
    }
    int n;
    if (strcmp(key, "buffer_size") == 0) {
        n = snprintf(out, outlen, "%zu", cfg.buffer_size);
    } else if (strcmp(key, "connect_timeout") == 0) {
        n = snprintf(out, outlen, "%u", cfg.connect_timeout_s);
    } else if (strcmp(key, "idle_timeout") == 0) {
        n = snprintf(out, outlen, "%u", cfg.idle_timeout_s);
    } else if (strcmp(key, "sniffer") == 0) {
        n = snprintf(out, outlen, "%s", cfg.sniffer_enabled ? "on" : "off");
    } else if (strcmp(key, "log_level") == 0) {
        n = snprintf(out, outlen, "%s", levelDescription(cfg.log_level));
    } else {
        return CONFIG_STR_NOT_FOUND;
    }
    return status_of(n >= 0 && (size_t) n < outlen);
}

config_status
config_set_str(const char *key, const char *value) {
    if (key == NULL || value == NULL) {
        return CONFIG_STR_INVALID;
    }
    unsigned long v;
    if (strcmp(key, "buffer_size") == 0) {
        return status_of(parse_uint(value, &v) && v <= CONFIG_BUFFER_SIZE_MAX
                         && config_set_buffer_size((size_t) v));
    }
    if (strcmp(key, "connect_timeout") == 0) {
        // el tope de unsigned long puede ser mayor que el de unsigned: se descarta antes de convertir
        return status_of(parse_uint(value, &v) && v <= CONFIG_CONNECT_TIMEOUT_MAX_S
                         && config_set_connect_timeout((unsigned) v));
    }
    if (strcmp(key, "idle_timeout") == 0) {
        return status_of(parse_uint(value, &v) && v <= CONFIG_IDLE_TIMEOUT_MAX_S
                         && config_set_idle_timeout((unsigned) v));
    }
    if (strcmp(key, "sniffer") == 0) {
        if (strcasecmp(value, "on") == 0) {
            config_set_sniffer(true);
        } else if (strcasecmp(value, "off") == 0) {
            config_set_sniffer(false);
        } else {
            return CONFIG_STR_INVALID;
        }
        return CONFIG_STR_OK;
    }
    if (strcmp(key, "log_level") == 0) {
        for (int l = DEBUG; l <= FATAL; l++) {
            if (strcasecmp(value, levelDescription((LOG_LEVEL) l)) == 0) {
                return status_of(config_set_log_level((LOG_LEVEL) l));
            }
        }
        return CONFIG_STR_INVALID;
    }
    return CONFIG_STR_NOT_FOUND;
}
