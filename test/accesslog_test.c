#include <check.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#include "accesslog.h"

// `make test` corre desde la raíz del repo y build/ ya existe.
#define LOG_PATH "build/accesslog_test.log"

static struct sockaddr_in
addr_v4(const char *ip, const unsigned short port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static struct sockaddr_in6
addr_v6(const char *ip, const unsigned short port) {
    struct sockaddr_in6 a;
    memset(&a, 0, sizeof(a));
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(port);
    inet_pton(AF_INET6, ip, &a.sin6_addr);
    return a;
}

static struct sockaddr_in
client_v4(void) {
    return addr_v4("192.0.2.7", 51234);
}

// Requests como los deja el parser de la Parte A: dest_port en network byte order.
static struct request
req_fqdn(const char *name, const unsigned short port) {
    struct request r;
    memset(&r, 0, sizeof(r));
    r.cmd = SOCKS_CMD_CONNECT;
    r.atyp = SOCKS_ATYP_DOMAIN;
    snprintf(r.dest.fqdn, sizeof(r.dest.fqdn), "%s", name);
    r.dest_port = htons(port);
    return r;
}

static struct request
req_v4(const char *ip, const unsigned short port) {
    struct request r;
    memset(&r, 0, sizeof(r));
    r.cmd = SOCKS_CMD_CONNECT;
    r.atyp = SOCKS_ATYP_IPV4;
    inet_pton(AF_INET, ip, &r.dest.ipv4);
    r.dest_port = htons(port);
    return r;
}

static struct request
req_v6(const char *ip, const unsigned short port) {
    struct request r;
    memset(&r, 0, sizeof(r));
    r.cmd = SOCKS_CMD_CONNECT;
    r.atyp = SOCKS_ATYP_IPV6;
    inet_pton(AF_INET6, ip, &r.dest.ipv6);
    r.dest_port = htons(port);
    return r;
}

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

START_TEST (test_line_format) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));
    const struct sockaddr_in c = client_v4();
    const struct sockaddr_in origin = addr_v4("93.184.216.34", 80);
    const struct request rq = req_fqdn("example.com", 80);
    accesslog_write("alice", (const struct sockaddr *) &c, &rq,
                    (const struct sockaddr *) &origin, SOCKS_REPLY_SUCCEEDED);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    // fecha ISO-8601 UTC: 2026-11-26T22:42:31Z
    ck_assert_int_eq(line[4], '-');
    ck_assert_int_eq(line[10], 'T');
    ck_assert_int_eq(line[19], 'Z');
    ck_assert_ptr_ne(strstr(line, " event=request "), NULL);
    ck_assert_ptr_ne(strstr(line, " user=alice "), NULL);
    ck_assert_ptr_ne(strstr(line, " client=192.0.2.7:51234 "), NULL);
    ck_assert_ptr_ne(strstr(line, " atyp=fqdn "), NULL);
    ck_assert_ptr_ne(strstr(line, " dest=example.com:80 "), NULL);
    // el nombre que pidió el cliente y la IP a la que realmente se conectó: se puede
    // hacer grep por cualquiera de los dos
    ck_assert_ptr_ne(strstr(line, " ip=93.184.216.34 "), NULL);
    ck_assert_ptr_ne(strstr(line, " rep=0x00\n"), NULL);
}
END_TEST

START_TEST (test_one_line_per_request_and_append) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    const struct sockaddr_in o4 = addr_v4("198.51.100.1", 443);
    const struct sockaddr_in6 o6 = addr_v6("2001:db8::1", 22);
    const struct request r4 = req_v4("198.51.100.1", 443);
    const struct request r6 = req_v6("2001:db8::1", 22);
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_write("alice", (const struct sockaddr *) &c, &r4,
                    (const struct sockaddr *) &o4, SOCKS_REPLY_CONNECTION_REFUSED);
    accesslog_close();
    // reabrir agrega al final, no pisa
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_write("bob", (const struct sockaddr *) &c, &r6,
                    (const struct sockaddr *) &o6, SOCKS_REPLY_HOST_UNREACHABLE);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, "user=alice"), NULL);
    ck_assert_ptr_ne(strstr(line, "atyp=ipv4"), NULL);
    ck_assert_ptr_ne(strstr(line, "rep=0x05"), NULL);
    ck_assert(read_line(1, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, "user=bob"), NULL);
    ck_assert_ptr_ne(strstr(line, "atyp=ipv6"), NULL);
    ck_assert(!read_line(2, line, sizeof(line)));
}
END_TEST

START_TEST (test_ipv6_in_brackets) {
    remove(LOG_PATH);
    const struct sockaddr_in6 c6 = addr_v6("::1", 5000);
    const struct sockaddr_in6 o6 = addr_v6("2001:db8::1", 22);
    const struct request rq = req_v6("2001:db8::1", 22);
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_write("alice", (const struct sockaddr *) &c6, &rq,
                    (const struct sockaddr *) &o6, SOCKS_REPLY_SUCCEEDED);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    // sin corchetes "::1:5000" no se sabría dónde termina la IP y empieza el puerto
    ck_assert_ptr_ne(strstr(line, " client=[::1]:5000 "), NULL);
    ck_assert_ptr_ne(strstr(line, " dest=[2001:db8::1]:22 "), NULL);
    // ip= no lleva puerto, así que va sin corchetes
    ck_assert_ptr_ne(strstr(line, " ip=2001:db8::1 "), NULL);
}
END_TEST

START_TEST (test_no_ip_when_name_did_not_resolve) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    const struct request rq = req_fqdn("no-existe.example", 80);
    ck_assert(accesslog_init(LOG_PATH));
    // REP 0x04 por getaddrinfo sin resultados: no hubo ninguna IP
    accesslog_write("alice", (const struct sockaddr *) &c, &rq, NULL, SOCKS_REPLY_HOST_UNREACHABLE);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " dest=no-existe.example:80 "), NULL);
    ck_assert_ptr_ne(strstr(line, " ip=- "), NULL);
    ck_assert_ptr_ne(strstr(line, " rep=0x04\n"), NULL);
}
END_TEST

START_TEST (test_flush_writes_the_buffer) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    const struct request rq = req_fqdn("a.com", 1);
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_write("alice", (const struct sockaddr *) &c, &rq, NULL, SOCKS_REPLY_SUCCEEDED);
    accesslog_flush();  // lo que hace main una vez por vuelta del selector

    // el proceso sigue vivo y el archivo sigue abierto: la línea ya tiene que estar en disco
    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, "user=alice"), NULL);
    accesslog_close();
}
END_TEST

START_TEST (test_flush_without_init_is_noop) {
    accesslog_flush();
}
END_TEST

START_TEST (test_anonymous_and_sanitized) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    const struct request ra = req_fqdn("a.com", 1);
    const struct request rb = req_fqdn("b.com", 1);
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_write(NULL, (const struct sockaddr *) &c, &ra, NULL, SOCKS_REPLY_GENERAL_FAILURE);
    // un usuario con espacio o salto de línea no puede partir la línea ni inyectar otra
    accesslog_write("mal user\nrep=0x00", (const struct sockaddr *) &c, &rb, NULL, SOCKS_REPLY_GENERAL_FAILURE);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " user=- "), NULL);
    ck_assert(read_line(1, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " user=mal_user_rep=0x00 "), NULL);
    ck_assert(!read_line(2, line, sizeof(line)));  // sigue siendo una sola línea
}
END_TEST

START_TEST (test_auth_fail_line) {
    remove(LOG_PATH);
    const struct sockaddr_in c = addr_v4("203.0.113.5", 40022);
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_auth_fail((const struct sockaddr *) &c, "admin", 5);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_int_eq(line[19], 'Z');
    ck_assert_ptr_ne(strstr(line, " event=auth_fail "), NULL);
    ck_assert_ptr_ne(strstr(line, " user=admin "), NULL);
    ck_assert_ptr_ne(strstr(line, " client=203.0.113.5:40022\n"), NULL);
    // no es un request: no tiene destino ni REP
    ck_assert_ptr_eq(strstr(line, "dest="), NULL);
    ck_assert_ptr_eq(strstr(line, "rep="), NULL);
    ck_assert(!read_line(1, line, sizeof(line)));
}
END_TEST

START_TEST (test_auth_fail_user_is_sanitized_and_bounded) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    ck_assert(accesslog_init(LOG_PATH));
    // bytes tal como llegan del cliente: con espacio, '\0' embebido y salto de línea
    accesslog_auth_fail((const struct sockaddr *) &c, "a b\0c\nevent=request", 19);
    accesslog_auth_fail((const struct sockaddr *) &c, NULL, 0);
    char big[300];
    memset(big, 'x', sizeof(big));
    accesslog_auth_fail((const struct sockaddr *) &c, big, sizeof(big));  // ULEN no confiable
    accesslog_close();

    char line[1024];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " user=a_b_c_event=request "), NULL);  // no inyecta otro campo
    ck_assert(read_line(1, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " user=- "), NULL);
    ck_assert(read_line(2, line, sizeof(line)));
    ck_assert(strlen(line) < 400);               // el usuario no hace crecer la línea sin tope
    ck_assert(!read_line(3, line, sizeof(line)));  // y siguen siendo 3 líneas
}
END_TEST

START_TEST (test_auth_fail_without_init_is_noop) {
    const struct sockaddr_in c = client_v4();
    accesslog_auth_fail((const struct sockaddr *) &c, "x", 1);
}
END_TEST

START_TEST (test_write_without_init_is_noop) {
    const struct sockaddr_in c = client_v4();
    const struct request rq = req_fqdn("a.com", 1);
    accesslog_write("alice", (const struct sockaddr *) &c, &rq, NULL, SOCKS_REPLY_SUCCEEDED);
    accesslog_close();  // cerrar sin abrir tampoco rompe
}
END_TEST

START_TEST (test_empty_user_is_dash) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    const struct request rq = req_fqdn("a.com", 1);
    ck_assert(accesslog_init(LOG_PATH));
    // s->username de la Parte A es "" mientras no hubo auth (no NULL)
    accesslog_write("", (const struct sockaddr *) &c, &rq, NULL, SOCKS_REPLY_GENERAL_FAILURE);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " user=- "), NULL);
}
END_TEST

START_TEST (test_unknown_atyp_does_not_crash) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    struct request rq = req_fqdn("ignorado", 80);
    rq.atyp = 0x09;  // request_error_unsupported_atyp: el parser no llegó a leer el destino
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_write("alice", (const struct sockaddr *) &c, &rq, NULL, SOCKS_REPLY_ATYP_NOT_SUPPORTED);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " atyp=unknown "), NULL);
    ck_assert_ptr_ne(strstr(line, " dest=-:0 "), NULL);
    ck_assert_ptr_ne(strstr(line, " rep=0x08\n"), NULL);
}
END_TEST

START_TEST (test_fqdn_is_sanitized) {
    remove(LOG_PATH);
    const struct sockaddr_in c = client_v4();
    const struct request rq = req_fqdn("a b\nrep=0x00", 80);
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_write("alice", (const struct sockaddr *) &c, &rq, NULL, SOCKS_REPLY_SUCCEEDED);
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " dest=a_b_rep=0x00:80 "), NULL);
    ck_assert(!read_line(1, line, sizeof(line)));
}
END_TEST

START_TEST (test_pop3_capture_line) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));
    accesslog_pop3_capture("alice", "mail.example.com", 110, "bob", "1234");
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_int_eq(line[19], 'Z');
    ck_assert_ptr_ne(strstr(line, " event=pop3_capture "), NULL);
    ck_assert_ptr_ne(strstr(line, " user=alice "), NULL);
    ck_assert_ptr_ne(strstr(line, " dest=mail.example.com:110 "), NULL);
    ck_assert_ptr_ne(strstr(line, " pop3_user=bob "), NULL);
    ck_assert_ptr_ne(strstr(line, " pop3_pass=1234\n"), NULL);
    ck_assert(!read_line(1, line, sizeof(line)));
}
END_TEST

START_TEST (test_pop3_capture_defaults_and_sanitizes) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));
    // sin usuario del proxy (nadie se autenticó todavía con RFC 1929) y con un
    // usuario/contraseña POP3 que traen espacios: no pueden partir la línea.
    accesslog_pop3_capture(NULL, "mail.example.com", 110, "b b", "1 2\n3");
    accesslog_close();

    char line[512];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_ptr_ne(strstr(line, " user=- "), NULL);
    ck_assert_ptr_ne(strstr(line, " pop3_user=b_b "), NULL);
    ck_assert_ptr_ne(strstr(line, " pop3_pass=1_2_3\n"), NULL);
    ck_assert(!read_line(1, line, sizeof(line)));  // sigue siendo una sola línea
}
END_TEST

START_TEST (test_pop3_capture_without_init_is_noop) {
    accesslog_pop3_capture("alice", "mail.example.com", 110, "bob", "1234");
}
END_TEST

START_TEST (test_init_fails_on_bad_path) {
    ck_assert(!accesslog_init("/no/existe/este/directorio/access.log"));
}
END_TEST

// Usuario único por evento, para reconocer cada línea en las recientes.
static void
log_auth_fail_n(const unsigned i) {
    const struct sockaddr_in c = client_v4();
    char user[16];
    snprintf(user, sizeof(user), "u%u", i);
    accesslog_auth_fail((const struct sockaddr *) &c, user, strlen(user));
}

START_TEST (test_recent_keeps_order) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));
    ck_assert_uint_eq(accesslog_recent_count(), 0);
    ck_assert_ptr_eq(accesslog_recent_at(0), NULL);

    for (unsigned i = 0; i < 3; i++) {
        log_auth_fail_n(i);
    }
    ck_assert_uint_eq(accesslog_recent_count(), 3);
    // de la más vieja a la más nueva, iguales a las del archivo (sin '\n')
    ck_assert_ptr_ne(strstr(accesslog_recent_at(0), " user=u0 "), NULL);
    ck_assert_ptr_ne(strstr(accesslog_recent_at(2), " user=u2 "), NULL);
    ck_assert_ptr_eq(strchr(accesslog_recent_at(2), '\n'), NULL);
    ck_assert_ptr_eq(accesslog_recent_at(3), NULL);
    accesslog_close();

    char line[512];
    ck_assert(read_line(1, line, sizeof(line)));
    ck_assert_int_eq(strncmp(line, accesslog_recent_at(1), strlen(accesslog_recent_at(1))), 0);
}
END_TEST

START_TEST (test_recent_wraps_around) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));
    const unsigned total = ACCESSLOG_RING_LINES + 5;
    for (unsigned i = 0; i < total; i++) {
        log_auth_fail_n(i);
    }
    // quedan solo las últimas ACCESSLOG_RING_LINES: de u5 a u68
    ck_assert_uint_eq(accesslog_recent_count(), ACCESSLOG_RING_LINES);
    char want[32];
    snprintf(want, sizeof(want), " user=u%u ", total - ACCESSLOG_RING_LINES);
    ck_assert_ptr_ne(strstr(accesslog_recent_at(0), want), NULL);
    snprintf(want, sizeof(want), " user=u%u ", total - 1);
    ck_assert_ptr_ne(strstr(accesslog_recent_at(ACCESSLOG_RING_LINES - 1), want), NULL);
    accesslog_close();

    // reabrir el log vacía las recientes
    ck_assert(accesslog_init(LOG_PATH));
    ck_assert_uint_eq(accesslog_recent_count(), 0);
    accesslog_close();
}
END_TEST

START_TEST (test_recent_truncates_long_lines) {
    remove(LOG_PATH);
    ck_assert(accesslog_init(LOG_PATH));
    // pop3_capture con campos largos: la línea pasa los ACCESSLOG_LINE_MAX bytes
    char user[300];
    memset(user, 'x', sizeof(user) - 1);
    user[sizeof(user) - 1] = '\0';
    char pass[300];
    memset(pass, 'y', sizeof(pass) - 1);
    pass[sizeof(pass) - 1] = '\0';
    accesslog_pop3_capture(user, "mail.example.com", 110, user, pass);

    const char *r = accesslog_recent_at(0);
    ck_assert_ptr_ne(r, NULL);
    ck_assert_uint_eq(strlen(r), ACCESSLOG_LINE_MAX - 1);
    ck_assert_str_eq(r + ACCESSLOG_LINE_MAX - 4, "...");
    accesslog_close();

    // en el archivo la línea va entera
    char line[2048];
    ck_assert(read_line(0, line, sizeof(line)));
    ck_assert_uint_gt(strlen(line), ACCESSLOG_LINE_MAX);
}
END_TEST

static Suite *
accesslog_suite(void) {
    Suite *s = suite_create("accesslog");
    TCase *tc = tcase_create("accesslog");
    tcase_add_test(tc, test_line_format);
    tcase_add_test(tc, test_one_line_per_request_and_append);
    tcase_add_test(tc, test_ipv6_in_brackets);
    tcase_add_test(tc, test_no_ip_when_name_did_not_resolve);
    tcase_add_test(tc, test_flush_writes_the_buffer);
    tcase_add_test(tc, test_flush_without_init_is_noop);
    tcase_add_test(tc, test_anonymous_and_sanitized);
    tcase_add_test(tc, test_auth_fail_line);
    tcase_add_test(tc, test_auth_fail_user_is_sanitized_and_bounded);
    tcase_add_test(tc, test_auth_fail_without_init_is_noop);
    tcase_add_test(tc, test_write_without_init_is_noop);
    tcase_add_test(tc, test_empty_user_is_dash);
    tcase_add_test(tc, test_unknown_atyp_does_not_crash);
    tcase_add_test(tc, test_fqdn_is_sanitized);
    tcase_add_test(tc, test_pop3_capture_line);
    tcase_add_test(tc, test_pop3_capture_defaults_and_sanitizes);
    tcase_add_test(tc, test_pop3_capture_without_init_is_noop);
    tcase_add_test(tc, test_init_fails_on_bad_path);
    tcase_add_test(tc, test_recent_keeps_order);
    tcase_add_test(tc, test_recent_wraps_around);
    tcase_add_test(tc, test_recent_truncates_long_lines);
    suite_add_tcase(s, tc);
    return s;
}

int
main(void) {
    SRunner *sr = srunner_create(accesslog_suite());
    srunner_run_all(sr, CK_NORMAL);
    const int failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
