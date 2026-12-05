#include <check.h>
#include <stdlib.h>

#include "config.h"

START_TEST (test_defaults) {
    config_init(true);
    const struct config *c = config_get();
    ck_assert_uint_eq(c->buffer_size, CONFIG_DEFAULT_BUFFER_SIZE);
    ck_assert_uint_eq(c->connect_timeout_s, CONFIG_DEFAULT_CONNECT_TIMEOUT_S);
    ck_assert_uint_eq(c->idle_timeout_s, CONFIG_DEFAULT_IDLE_TIMEOUT_S);
    ck_assert(c->sniffer_enabled);
}
END_TEST

START_TEST (test_sniffer_follows_command_line) {
    config_init(false);  // -N
    ck_assert(!config_get()->sniffer_enabled);
    config_set_sniffer(true);
    ck_assert(config_get()->sniffer_enabled);
}
END_TEST

START_TEST (test_buffer_size_range) {
    config_init(true);
    ck_assert(config_set_buffer_size(CONFIG_BUFFER_SIZE_MIN));
    ck_assert(config_set_buffer_size(CONFIG_BUFFER_SIZE_MAX));
    ck_assert(!config_set_buffer_size(CONFIG_BUFFER_SIZE_MIN - 1));
    ck_assert(!config_set_buffer_size(CONFIG_BUFFER_SIZE_MAX + 1));
    ck_assert(!config_set_buffer_size(0));
    // un valor rechazado no cambia lo que había
    ck_assert_uint_eq(config_get()->buffer_size, CONFIG_BUFFER_SIZE_MAX);
}
END_TEST

START_TEST (test_timeouts_range) {
    config_init(true);
    ck_assert(config_set_connect_timeout(30));
    ck_assert_uint_eq(config_get()->connect_timeout_s, 30);
    ck_assert(!config_set_connect_timeout(0));   // un connect sin tiempo no tiene sentido
    ck_assert(!config_set_connect_timeout(CONFIG_CONNECT_TIMEOUT_MAX_S + 1));
    ck_assert_uint_eq(config_get()->connect_timeout_s, 30);

    ck_assert(config_set_idle_timeout(0));       // 0 = sin timeout de inactividad
    ck_assert_uint_eq(config_get()->idle_timeout_s, 0);
    ck_assert(!config_set_idle_timeout(CONFIG_IDLE_TIMEOUT_MAX_S + 1));
    ck_assert_uint_eq(config_get()->idle_timeout_s, 0);
}
END_TEST

START_TEST (test_log_level) {
    config_init(true);
    ck_assert(config_set_log_level(ERROR));
    ck_assert_int_eq(config_get()->log_level, ERROR);
    ck_assert_int_eq(current_level, ERROR);  // cambia el nivel global del logger
    ck_assert(!config_set_log_level((LOG_LEVEL) 99));
    ck_assert_int_eq(current_level, ERROR);
}
END_TEST

START_TEST (test_get_str_defaults) {
    config_init(true);
    char v[32];
    ck_assert_int_eq(config_get_str("buffer_size", v, sizeof(v)), CONFIG_STR_OK);
    ck_assert_str_eq(v, "4096");
    ck_assert_int_eq(config_get_str("connect_timeout", v, sizeof(v)), CONFIG_STR_OK);
    ck_assert_str_eq(v, "10");
    ck_assert_int_eq(config_get_str("idle_timeout", v, sizeof(v)), CONFIG_STR_OK);
    ck_assert_str_eq(v, "300");
    ck_assert_int_eq(config_get_str("sniffer", v, sizeof(v)), CONFIG_STR_OK);
    ck_assert_str_eq(v, "on");
    config_init(false);
    ck_assert_int_eq(config_get_str("sniffer", v, sizeof(v)), CONFIG_STR_OK);
    ck_assert_str_eq(v, "off");
}
END_TEST

START_TEST (test_get_str_unknown_key_and_small_buffer) {
    config_init(true);
    char v[32];
    ck_assert_int_eq(config_get_str("no_existe", v, sizeof(v)), CONFIG_STR_NOT_FOUND);
    ck_assert_int_eq(config_get_str("BUFFER_SIZE", v, sizeof(v)), CONFIG_STR_NOT_FOUND);  // las claves van en minúsculas
    char tiny[3];
    ck_assert_int_eq(config_get_str("buffer_size", tiny, sizeof(tiny)), CONFIG_STR_INVALID);  // "4096" no entra
}
END_TEST

START_TEST (test_set_str_roundtrip) {
    config_init(true);
    char v[32];
    ck_assert_int_eq(config_set_str("buffer_size", "8192"), CONFIG_STR_OK);
    ck_assert_uint_eq(config_get()->buffer_size, 8192);
    ck_assert_int_eq(config_set_str("connect_timeout", "25"), CONFIG_STR_OK);
    ck_assert_uint_eq(config_get()->connect_timeout_s, 25);
    ck_assert_int_eq(config_set_str("idle_timeout", "0"), CONFIG_STR_OK);
    ck_assert_uint_eq(config_get()->idle_timeout_s, 0);
    ck_assert_int_eq(config_set_str("sniffer", "off"), CONFIG_STR_OK);
    ck_assert(!config_get()->sniffer_enabled);
    ck_assert_int_eq(config_set_str("sniffer", "ON"), CONFIG_STR_OK);  // sin distinguir mayúsculas
    ck_assert(config_get()->sniffer_enabled);
    ck_assert_int_eq(config_set_str("log_level", "error"), CONFIG_STR_OK);
    ck_assert_int_eq(current_level, ERROR);
    ck_assert_int_eq(config_get_str("log_level", v, sizeof(v)), CONFIG_STR_OK);
    ck_assert_str_eq(v, "ERROR");
}
END_TEST

START_TEST (test_set_str_rejects_bad_values_without_changing_anything) {
    config_init(true);
    const char *bad[][2] = {
        {"buffer_size", "abc"}, {"buffer_size", ""}, {"buffer_size", "-1"}, {"buffer_size", "+4096"},
        {"buffer_size", " 4096"}, {"buffer_size", "4096x"}, {"buffer_size", "511"},
        {"buffer_size", "1048577"}, {"buffer_size", "99999999999999999999999"},
        {"connect_timeout", "0"}, {"connect_timeout", "301"}, {"connect_timeout", "4294967306"},
        {"idle_timeout", "86401"},
        {"sniffer", "maybe"}, {"sniffer", "1"}, {"sniffer", ""},
        {"log_level", "TRACE"}, {"log_level", ""},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        ck_assert_msg(config_set_str(bad[i][0], bad[i][1]) == CONFIG_STR_INVALID,
                      "%s=%s debería ser inválido", bad[i][0], bad[i][1]);
    }
    const struct config *c = config_get();
    ck_assert_uint_eq(c->buffer_size, CONFIG_DEFAULT_BUFFER_SIZE);
    ck_assert_uint_eq(c->connect_timeout_s, CONFIG_DEFAULT_CONNECT_TIMEOUT_S);
    ck_assert_uint_eq(c->idle_timeout_s, CONFIG_DEFAULT_IDLE_TIMEOUT_S);
    ck_assert(c->sniffer_enabled);
}
END_TEST

START_TEST (test_set_str_unknown_key) {
    config_init(true);
    ck_assert_int_eq(config_set_str("no_existe", "1"), CONFIG_STR_NOT_FOUND);
}
END_TEST

static Suite *
config_suite(void) {
    Suite *s = suite_create("config");
    TCase *tc = tcase_create("config");
    tcase_add_test(tc, test_defaults);
    tcase_add_test(tc, test_sniffer_follows_command_line);
    tcase_add_test(tc, test_buffer_size_range);
    tcase_add_test(tc, test_timeouts_range);
    tcase_add_test(tc, test_log_level);
    tcase_add_test(tc, test_get_str_defaults);
    tcase_add_test(tc, test_get_str_unknown_key_and_small_buffer);
    tcase_add_test(tc, test_set_str_roundtrip);
    tcase_add_test(tc, test_set_str_rejects_bad_values_without_changing_anything);
    tcase_add_test(tc, test_set_str_unknown_key);
    suite_add_tcase(s, tc);
    return s;
}

int
main(void) {
    SRunner *sr = srunner_create(config_suite());
    srunner_run_all(sr, CK_NORMAL);
    const int failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
