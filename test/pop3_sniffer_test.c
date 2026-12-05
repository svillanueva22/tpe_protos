#include <check.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "accesslog.h"
#include "config.h"
#include "pop3_sniffer.h"

// `make test` corre desde la raíz del repo y build/ ya existe.
#define LOG_PATH "build/pop3_sniffer_test.log"

// Lee la línea `n` (desde 0) del archivo de log; devuelve false si no existe.
static bool
read_line(const int n, char *buf, const size_t len) {
    FILE *f = fopen(LOG_PATH, "r");
    if (f == NULL) {
        return false;
    }
    bool ok = false;
    for (int i = 0; i <= n; i++) {
        ok = fgets(buf, (int) len, f) != NULL;
        if (!ok) {
            break;
        }
    }
    fclose(f);
    return ok;
}

// Alimenta `s` byte a byte (para probar que el parser no necesita el mensaje entero de
// una vez), con los bytes de `str` en el sentido `dir`.
static void
feed_str(struct pop3_sniffer *s, const char *str, const enum pop3_dir dir) {
    for (size_t i = 0; str[i] != '\0'; i++) {
        pop3_sniffer_feed(s, (const uint8_t *) &str[i], 1, dir);
    }
}

START_TEST (test_applies_only_for_port_110_and_when_enabled) {
    config_init(true);
    ck_assert(pop3_sniffer_applies(110));
    ck_assert(!pop3_sniffer_applies(80));
    ck_assert(!pop3_sniffer_applies(995));  // POP3S va cifrado: no se disecta

    config_set_sniffer(false);              // toggle de runtime o -N
    ck_assert(!pop3_sniffer_applies(110));

    config_init(false);
    ck_assert(!pop3_sniffer_applies(110));
}
END_TEST

START_TEST (test_init_copies_and_truncates) {
    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "mail.example.com", 110);
    ck_assert(s.active);
    ck_assert_str_eq(s.proxy_user, "alice");
    ck_assert_str_eq(s.dest, "mail.example.com");
    ck_assert_uint_eq(s.dest_port, 110);

    char long_name[300];
    memset(long_name, 'x', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    pop3_sniffer_init(&s, long_name, long_name, 110);
    ck_assert_uint_eq(strlen(s.proxy_user), sizeof(s.proxy_user) - 1);  // truncado, con '\0'
    ck_assert_uint_eq(strlen(s.dest), sizeof(s.dest) - 1);

    pop3_sniffer_init(&s, NULL, "h", 110);  // sin usuario de proxy
    ck_assert_str_eq(s.proxy_user, "");
}
END_TEST

START_TEST (test_feed_does_not_touch_the_data) {
    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "h", 110);
    uint8_t data[] = "USER bob\r\nPASS 1234\r\n";
    uint8_t copy[sizeof(data)];
    memcpy(copy, data, sizeof(data));
    for (size_t i = 0; i + 1 < sizeof(data); i++) {  // de a un byte
        pop3_sniffer_feed(&s, data + i, 1, POP3_C2S);
    }
    pop3_sniffer_feed(&s, (const uint8_t *) "+OK\r\n", 5, POP3_S2C);
    ck_assert_int_eq(memcmp(data, copy, sizeof(data)), 0);  // el flujo queda igual
}
END_TEST

START_TEST (test_captures_user_and_pass_confirmed_by_ok) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));

    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "mail.example.com", 110);

    feed_str(&s, "USER bob\r\n", POP3_C2S);
    // la respuesta del servidor al USER no importa (y acá se manda de a un byte, para
    // probar que el parser no se confunde): el sniffer la ignora mientras espera el PASS.
    feed_str(&s, "+OK\r\n", POP3_S2C);
    feed_str(&s, "PASS 1234\r\n", POP3_C2S);
    feed_str(&s, "+OK Logged in.\r\n", POP3_S2C);  // recién acá se confirma y se loguea

    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " event=pop3_capture "), NULL);
    ck_assert_ptr_ne(strstr(line, " user=alice "), NULL);
    ck_assert_ptr_ne(strstr(line, " dest=mail.example.com:110 "), NULL);
    ck_assert_ptr_ne(strstr(line, " pop3_user=bob "), NULL);
    ck_assert_ptr_ne(strstr(line, " pop3_pass=1234\n"), NULL);
    ck_assert(!read_line(1, line, sizeof(line)));  // una sola línea: no se loguea dos veces
}
END_TEST

START_TEST (test_err_discards_the_password_without_logging) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));

    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "mail.example.com", 110);

    feed_str(&s, "USER bob\r\n", POP3_C2S);
    feed_str(&s, "PASS mala\r\n", POP3_C2S);
    feed_str(&s, "-ERR authentication failed\r\n", POP3_S2C);
    accesslog_close();

    char line[512];
    ck_assert(!read_line(0, line, sizeof(line)));  // nada logueado: no hubo +OK
}
END_TEST

START_TEST (test_retries_after_a_rejected_login) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));

    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "mail.example.com", 110);

    feed_str(&s, "USER bob\r\n", POP3_C2S);
    feed_str(&s, "PASS mala\r\n", POP3_C2S);
    feed_str(&s, "-ERR\r\n", POP3_S2C);
    // el mismo cliente reintenta con la contraseña correcta: el sniffer vuelve a esperar
    // un USER y captura el segundo intento.
    feed_str(&s, "USER bob\r\n", POP3_C2S);
    feed_str(&s, "PASS buena\r\n", POP3_C2S);
    feed_str(&s, "+OK\r\n", POP3_S2C);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " pop3_user=bob "), NULL);
    ck_assert_ptr_ne(strstr(line, " pop3_pass=buena\n"), NULL);
    ck_assert(!read_line(1, line, sizeof(line)));
}
END_TEST

START_TEST (test_ignores_other_commands_before_user) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));

    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "mail.example.com", 110);

    feed_str(&s, "CAPA\r\n", POP3_C2S);        // comando sin USER: se ignora
    feed_str(&s, "USER bob\r\n", POP3_C2S);
    feed_str(&s, "PASS 1234\r\n", POP3_C2S);
    feed_str(&s, "+OK\r\n", POP3_S2C);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " pop3_user=bob "), NULL);
}
END_TEST

START_TEST (test_second_user_before_pass_replaces_the_first) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));

    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "mail.example.com", 110);

    feed_str(&s, "USER primero\r\n", POP3_C2S);
    feed_str(&s, "USER segundo\r\n", POP3_C2S);  // sin mandar PASS del primero
    feed_str(&s, "PASS 1234\r\n", POP3_C2S);
    feed_str(&s, "+OK\r\n", POP3_S2C);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " pop3_user=segundo "), NULL);
}
END_TEST

START_TEST (test_truncates_long_user_and_pass) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));

    struct pop3_sniffer s;
    pop3_sniffer_init(&s, "alice", "mail.example.com", 110);

    char long_user[300];
    memset(long_user, 'u', sizeof(long_user) - 1);
    long_user[sizeof(long_user) - 1] = '\0';

    // "USER " + nombre largo: también ejercita el camino en el que la línea no entra en
    // el buffer fijo de 96 bytes (se descarta sin romper nada).
    char cmd[320];
    snprintf(cmd, sizeof(cmd), "USER %s\r\n", long_user);
    feed_str(&s, cmd, POP3_C2S);
    // la línea de arriba no entró en el buffer: se descarta, sigue esperando un USER.
    feed_str(&s, "USER bob\r\n", POP3_C2S);
    feed_str(&s, "PASS 1234\r\n", POP3_C2S);
    feed_str(&s, "+OK\r\n", POP3_S2C);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " pop3_user=bob "), NULL);  // no el nombre largo descartado
}
END_TEST

START_TEST (test_inactive_sniffer_feed_is_noop) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));

    struct pop3_sniffer s;
    memset(&s, 0, sizeof(s));  // como queda sin pasar por pop3_sniffer_init: active = false

    feed_str(&s, "USER bob\r\n", POP3_C2S);
    feed_str(&s, "PASS 1234\r\n", POP3_C2S);
    feed_str(&s, "+OK\r\n", POP3_S2C);
    accesslog_close();

    char line[512];
    ck_assert(!read_line(0, line, sizeof(line)));
}
END_TEST

static Suite *
pop3_suite(void) {
    Suite *s = suite_create("pop3_sniffer");
    TCase *tc = tcase_create("pop3_sniffer");
    tcase_add_test(tc, test_applies_only_for_port_110_and_when_enabled);
    tcase_add_test(tc, test_init_copies_and_truncates);
    tcase_add_test(tc, test_feed_does_not_touch_the_data);
    tcase_add_test(tc, test_captures_user_and_pass_confirmed_by_ok);
    tcase_add_test(tc, test_err_discards_the_password_without_logging);
    tcase_add_test(tc, test_retries_after_a_rejected_login);
    tcase_add_test(tc, test_ignores_other_commands_before_user);
    tcase_add_test(tc, test_second_user_before_pass_replaces_the_first);
    tcase_add_test(tc, test_truncates_long_user_and_pass);
    tcase_add_test(tc, test_inactive_sniffer_feed_is_noop);
    suite_add_tcase(s, tc);
    return s;
}

int
main(void) {
    SRunner *sr = srunner_create(pop3_suite());
    srunner_run_all(sr, CK_NORMAL);
    const int failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
