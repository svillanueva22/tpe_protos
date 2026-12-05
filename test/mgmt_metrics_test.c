#include <check.h>
#include <stdlib.h>
#include <string.h>

#include "metrics.h"
#include "mgmt.h"

START_TEST (test_all_keys_present_in_order) {
    metrics_init();
    char out[1024];
    mgmt_format_metrics(out, sizeof(out));
    const char *keys[] = {
        "conexiones_historicas=0\n", "conexiones_concurrentes=0\n", "conexiones_pico=0\n",
        "bytes_cliente_a_origen=0\n", "bytes_origen_a_cliente=0\n", "bytes_totales=0\n",
        "auth_ok=0\n", "fallos_auth=0\n",
        "rep_0x00=0\n", "rep_0x01=0\n", "rep_0x02=0\n", "rep_0x03=0\n", "rep_0x04=0\n",
        "rep_0x05=0\n", "rep_0x06=0\n", "rep_0x07=0\n", "rep_0x08=0\n",
    };
    const char *pos = out;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        const char *found = strstr(pos, keys[i]);
        ck_assert_msg(found != NULL, "falta o esta fuera de orden: %s", keys[i]);
        pos = found + strlen(keys[i]);
    }
    ck_assert_str_eq(pos, "");  // ninguna linea de mas
}
END_TEST

START_TEST (test_values_come_from_metrics) {
    metrics_init();
    metrics_conn_open();
    metrics_conn_open();
    metrics_conn_close();
    metrics_bytes(METRICS_C2O, 100);
    metrics_bytes(METRICS_O2C, 250);
    metrics_auth_ok();
    metrics_auth_fail();
    metrics_auth_fail();
    metrics_rep(0x00);
    metrics_rep(0x05);
    metrics_rep(0x05);

    char out[1024];
    mgmt_format_metrics(out, sizeof(out));
    ck_assert_ptr_ne(strstr(out, "conexiones_historicas=2\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "conexiones_concurrentes=1\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "conexiones_pico=2\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "bytes_cliente_a_origen=100\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "bytes_origen_a_cliente=250\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "bytes_totales=350\n"), NULL);  // la suma de los dos sentidos
    ck_assert_ptr_ne(strstr(out, "auth_ok=1\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "fallos_auth=2\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "rep_0x00=1\n"), NULL);
    ck_assert_ptr_ne(strstr(out, "rep_0x05=2\n"), NULL);
}
END_TEST

START_TEST (test_small_buffer_cuts_on_a_whole_line) {
    metrics_init();
    char out[40];
    mgmt_format_metrics(out, sizeof(out));
    ck_assert(strlen(out) < sizeof(out));
    // "conexiones_historicas=0\n" (24) entra; la siguiente no: no queda una linea partida
    ck_assert_str_eq(out, "conexiones_historicas=0\n");
}
END_TEST

static Suite *
mgmt_metrics_suite(void) {
    Suite *s = suite_create("mgmt_metrics");
    TCase *tc = tcase_create("mgmt_metrics");
    tcase_add_test(tc, test_all_keys_present_in_order);
    tcase_add_test(tc, test_values_come_from_metrics);
    tcase_add_test(tc, test_small_buffer_cuts_on_a_whole_line);
    suite_add_tcase(s, tc);
    return s;
}

int
main(void) {
    SRunner *sr = srunner_create(mgmt_metrics_suite());
    srunner_run_all(sr, CK_NORMAL);
    const int failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
