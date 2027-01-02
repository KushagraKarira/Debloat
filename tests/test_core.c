/*
 * Android Debloater - Headless Core Unit Tests (GLib g_test)
 *
 * Covers pure logic in src/adb.c, src/packages.c, and src/undo.c without
 * needing GTK4, a graphical display, or a connected Android device.
 */

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/wait.h>
#include "../src/adb.h"
#include "../src/packages.h"
#include "../src/qr.h"
#include "../src/undo.h"

static void test_parse_devices_output(void) {
    const gchar *sample =
        "* daemon not running; starting now at tcp:5037\n"
        "List of devices attached\n"
        "R5CT1234AB\tdevice\n"
        "192.168.1.25:5555\tunauthorized\n"
        "emulator-5554\toffline\n"
        "\n";

    GPtrArray *devices = adb_parse_devices_output(sample);
    g_assert_cmpuint(devices->len, ==, 3);

    AdbDeviceInfo *d0 = g_ptr_array_index(devices, 0);
    g_assert_cmpstr(d0->serial, ==, "R5CT1234AB");
    g_assert_cmpstr(d0->state, ==, "device");

    AdbDeviceInfo *d1 = g_ptr_array_index(devices, 1);
    g_assert_cmpstr(d1->serial, ==, "192.168.1.25:5555");
    g_assert_cmpstr(d1->state, ==, "unauthorized");

    AdbDeviceInfo *d2 = g_ptr_array_index(devices, 2);
    g_assert_cmpstr(d2->serial, ==, "emulator-5554");
    g_assert_cmpstr(d2->state, ==, "offline");

    g_ptr_array_free(devices, TRUE);
}

static void test_parse_installed_packages(void) {
    const gchar *sample =
        "package:com.samsung.android.bixby.agent\n"
        "package:com.miui.msa.global\n"
        "not-a-package-line\n";
    GHashTable *set = adb_parse_installed_packages_output(sample);
    g_assert_cmpuint(g_hash_table_size(set), ==, 2);
    g_assert_true(g_hash_table_contains(set, "com.samsung.android.bixby.agent"));
    g_assert_true(g_hash_table_contains(set, "com.miui.msa.global"));
    g_assert_false(g_hash_table_contains(set, "com.example.missing"));
    g_hash_table_destroy(set);
}

static void test_oem_matching_brand_priority(void) {
    /* Sub-brand should win over parent OEM manufacturer string */
    g_assert_cmpstr(adb_match_manufacturer("Xiaomi", "POCO"), ==, "Xiaomi");
    g_assert_cmpstr(adb_match_manufacturer("OPPO", "realme"), ==, "RealMe");
    g_assert_cmpstr(adb_match_manufacturer("HUAWEI", "HONOR"), ==, "Honor");
    g_assert_cmpstr(adb_match_manufacturer("samsung", NULL), ==, "Samsung");
    g_assert_cmpstr(adb_match_manufacturer("Nothing", "Nothing"), ==, "Nothing");
    g_assert_cmpstr(adb_match_manufacturer("Nothing", "CMF"), ==, "Nothing");
    g_assert_cmpstr(adb_match_manufacturer("LENOVO", "Lenovo"), ==, "Lenovo");
    g_assert_cmpstr(adb_match_manufacturer("Amazon", "Amazon"), ==, "Amazon");
    g_assert_cmpstr(adb_match_manufacturer("LGE", "lge"), ==, "LG");
    g_assert_cmpstr(adb_match_manufacturer("LG", NULL), ==, "LG");
    g_assert_cmpstr(adb_match_manufacturer("ONYX", "BOOX"), ==, "Onyx");
    g_assert_cmpstr(adb_match_manufacturer("Bigme", NULL), ==, "Bigme");
    g_assert_cmpstr(adb_match_manufacturer("Blackview", NULL), ==, "Blackview");
    g_assert_cmpstr(adb_match_manufacturer("Meizu", NULL), ==, "Meizu");
    g_assert_cmpstr(adb_match_manufacturer("Fairphone", NULL), ==, "Fairphone");
    g_assert_cmpstr(adb_match_manufacturer("Unihertz", NULL), ==, "Unihertz");
    g_assert_cmpstr(adb_match_manufacturer("Wiko", NULL), ==, "Wiko");
    g_assert_cmpstr(adb_match_manufacturer("NVIDIA", "SHIELD"), ==, "AndroidTV");
    g_assert_cmpstr(adb_match_manufacturer("ZTE", "RedMagic"), ==, "ZTE");
    g_assert_null(adb_match_manufacturer("UnknownOEM", "MysteryBrand"));
}

static void test_adb_output_helpers(void) {
    g_assert_true(adb_output_is_uninstall_ok("Success\n"));
    g_assert_false(adb_output_is_uninstall_ok("Failure [DELETE_FAILED_INTERNAL_ERROR]\n"));

    g_assert_true(adb_output_is_disable_ok("Package com.foo new state: disabled-user\n"));
    g_assert_false(adb_output_is_disable_ok("SecurityException: protected\n"));

    g_assert_true(adb_output_is_restore_ok(0, "Package com.foo installed for user: 0\n", ""));
    g_assert_false(adb_output_is_restore_ok(0, "Package com.foo doesn't exist\n", ""));
    g_assert_false(adb_output_is_restore_ok(0, "Failure [not installed]\n", ""));
}

static void test_packages_shared_and_flags(void) {
    const gchar *ini =
        "[Shared]\n"
        "com.facebook.services = Meta Services|safe|Background telemetry|social,telemetry\n"
        "[Samsung]\n"
        "com.facebook.services = @shared\n"
        "com.heytap.market = App Market|caution|Protected store|ads,store,disable-only\n"
        "[Google]\n"
        "com.google.android.apps.podcasts = Google Podcasts|safe|Discontinued|media,legacy\n"
        "[Xiaomi]\n"
        "com.facebook.services = @shared\n"
        "[OnePlus]\n"
        "com.facebook.services = @shared\n";

    GKeyFile *kf = NULL;
    GError *error = NULL;
    g_assert_true(packages_validate_ini_data(ini, strlen(ini), &kf, &error));
    g_assert_no_error(error);

    /* Categories exclude [Shared] */
    GPtrArray *cats = packages_get_categories(kf);
    g_assert_cmpuint(cats->len, ==, 4);
    g_ptr_array_free(cats, TRUE);

    /* @shared resolves correctly */
    PackageEntry *fb = packages_parse_entry(kf, "Samsung", "com.facebook.services");
    g_assert_nonnull(fb);
    g_assert_cmpstr(fb->display_name, ==, "Meta Services");
    g_assert_cmpstr(fb->description, ==, "Background telemetry");
    g_assert_true(packages_has_flag(fb->flags, "social"));
    g_assert_true(packages_has_flag(fb->flags, "telemetry"));
    g_assert_false(packages_has_flag(fb->flags, "ads"));
    g_assert_false(fb->disable_only);
    package_entry_free(fb);

    /* disable-only detection and exact token match */
    PackageEntry *mkt = packages_parse_entry(kf, "Samsung", "com.heytap.market");
    g_assert_nonnull(mkt);
    g_assert_cmpint(mkt->risk, ==, RISK_CAUTION);
    g_assert_true(mkt->disable_only);
    g_assert_true(packages_has_flag(mkt->flags, "ads"));
    g_assert_false(packages_has_flag(mkt->flags, "ad"));
    package_entry_free(mkt);

    /* ALL_BLOAT deduplicates com.facebook.services */
    GPtrArray *all = packages_get_for_category(kf, ALL_BLOAT_CATEGORY_ID);
    g_assert_cmpuint(all->len, ==, 3);
    g_ptr_array_free(all, TRUE);

    g_key_file_free(kf);
}

static void test_packages_rejects_garbage(void) {
    const gchar *html = "<html><body>Captive Portal Login</body></html>";
    GError *error = NULL;
    g_assert_false(packages_validate_ini_data(html, strlen(html), NULL, &error));
    g_assert_nonnull(error);
    g_error_free(error);
}

static void test_undo_round_trip(void) {
    const gchar *serial = "TEST_DEVICE_192.168.1.2:5555";
    g_assert_true(undo_add_entry(serial, "com.example.bloat", "Example Bloat", "disabled"));
    g_assert_true(undo_add_entry(serial, "com.example.ads", "Example Ads", "uninstalled"));

    GPtrArray *entries = undo_load_for_device(serial);
    g_assert_cmpuint(entries->len, ==, 2);
    g_ptr_array_free(entries, TRUE);

    g_assert_true(undo_remove_entry(serial, "com.example.bloat"));
    entries = undo_load_for_device(serial);
    g_assert_cmpuint(entries->len, ==, 1);
    UndoEntry *remaining = g_ptr_array_index(entries, 0);
    g_assert_cmpstr(remaining->package_name, ==, "com.example.ads");
    g_ptr_array_free(entries, TRUE);

    /* Clean up test file */
    gchar *path = undo_get_file_path(serial);
    g_unlink(path);
    g_free(path);
}

static void test_extract_host(void) {
    gchar *h = NULL;

    h = adb_extract_host("192.168.1.10:37123");
    g_assert_cmpstr(h, ==, "192.168.1.10");
    g_free(h);

    h = adb_extract_host("  192.168.1.10:  ");
    g_assert_cmpstr(h, ==, "192.168.1.10");
    g_free(h);

    h = adb_extract_host("10.0.0.5");
    g_assert_cmpstr(h, ==, "10.0.0.5");
    g_free(h);

    h = adb_extract_host("[fe80::1]:41235");
    g_assert_cmpstr(h, ==, "[fe80::1]");
    g_free(h);

    h = adb_extract_host("fe80::1");
    g_assert_cmpstr(h, ==, "[fe80::1]");
    g_free(h);

    g_assert_null(adb_extract_host(""));
    g_assert_null(adb_extract_host("   "));
    g_assert_null(adb_extract_host(":37123"));
    g_assert_null(adb_extract_host("[]:37123"));
    g_assert_null(adb_extract_host(NULL));
}

static void test_parse_mdns_services(void) {
    const gchar *sample =
        "List of discovered mdns services\n"
        "studio-1a2b3c4d\t_adb-tls-pairing._tcp\t192.168.1.10:37123\n"
        "studio-1a2b3c4d   _adb-tls-pairing._tcp.   [fe80::1]:37123\n"
        "adb-R5CT1234AB-XyZ\t_adb-tls-connect._tcp\t192.168.1.10:41235\n"
        "malformed-line\n"
        "\n";

    GPtrArray *pairing = adb_parse_mdns_services_output(sample, "_adb-tls-pairing._tcp");
    g_assert_cmpuint(pairing->len, ==, 2);
    AdbMdnsService *p0 = g_ptr_array_index(pairing, 0);
    g_assert_cmpstr(p0->instance, ==, "studio-1a2b3c4d");
    g_assert_cmpstr(p0->service_type, ==, "_adb-tls-pairing._tcp");
    g_assert_cmpstr(p0->address, ==, "192.168.1.10:37123");
    AdbMdnsService *p1 = g_ptr_array_index(pairing, 1);
    g_assert_cmpstr(p1->address, ==, "[fe80::1]:37123");
    g_ptr_array_free(pairing, TRUE);

    GPtrArray *connect = adb_parse_mdns_services_output(sample, "_adb-tls-connect._tcp");
    g_assert_cmpuint(connect->len, ==, 1);
    AdbMdnsService *c0 = g_ptr_array_index(connect, 0);
    g_assert_cmpstr(c0->address, ==, "192.168.1.10:41235");
    g_ptr_array_free(connect, TRUE);
}

static void test_qr_encode(void) {
    const char *payload = "WIFI:T:ADB;S:studio-1a2b3c4d;P:aB3dE5gH7jK9;;";
    QrCode qr;
    g_assert_true(qr_encode((const uint8_t *)payload, strlen(payload), &qr));
    g_assert_cmpint(qr.version, ==, 4);
    g_assert_cmpint(qr.size, ==, 33);

    /* Top-left finder corners and dark module must be dark */
    g_assert_true(qr_get_module(&qr, 0, 0));
    g_assert_true(qr_get_module(&qr, 6, 0));
    g_assert_true(qr_get_module(&qr, 0, 6));
    g_assert_true(qr_get_module(&qr, 3, 3));
    g_assert_false(qr_get_module(&qr, 1, 1));
    g_assert_true(qr_get_module(&qr, 8, 4 * qr.version + 9));

    /* Payloads > 62 bytes must be rejected */
    const uint8_t big[63] = {0};
    g_assert_false(qr_encode(big, sizeof(big), &qr));
}

static void test_packages_repo_ini(void) {
    GKeyFile *kf = packages_load_default("packages.ini", NULL);
    g_assert_nonnull(kf);

    GPtrArray *cats = packages_get_categories(kf);
    g_assert_cmpuint(cats->len, ==, 32);
    for (guint i = 0; i < cats->len; i++) {
        const gchar *cat = (const gchar *)g_ptr_array_index(cats, i);
        const gchar *sub = packages_category_subtitle(cat);
        g_assert_cmpstr(sub, !=, "Custom Category");
        GPtrArray *pkgs = packages_get_for_category(kf, cat);
        g_assert_cmpuint(pkgs->len, >, 0);
        g_ptr_array_free(pkgs, TRUE);
    }
    g_ptr_array_free(cats, TRUE);

    /* Verify Lenovo tablet and Amazon Fire tablet entries resolve cleanly */
    PackageEntry *lenovo_tips = packages_parse_entry(kf, "Lenovo", "com.tblenovo.lenovotips");
    g_assert_nonnull(lenovo_tips);
    g_assert_cmpint(lenovo_tips->risk, ==, RISK_SAFE);
    g_assert_true(packages_has_flag(lenovo_tips->flags, "tablet"));
    package_entry_free(lenovo_tips);

    PackageEntry *lenovo_id = packages_parse_entry(kf, "Lenovo", "com.lenovo.lsf.user");
    g_assert_nonnull(lenovo_id);
    g_assert_cmpstr(lenovo_id->display_name, ==, "Lenovo ID");
    package_entry_free(lenovo_id);

    PackageEntry *fire_kso = packages_parse_entry(kf, "Amazon", "com.amazon.kindle.kso");
    g_assert_nonnull(fire_kso);
    g_assert_true(fire_kso->disable_only);
    g_assert_true(packages_has_flag(fire_kso->flags, "tablet"));
    package_entry_free(fire_kso);

    /* Verify safety overrides and new AndroidTV / Wiko categories */
    PackageEntry *htmlv = packages_parse_entry(kf, "Google", "com.android.htmlviewer");
    g_assert_nonnull(htmlv);
    g_assert_cmpint(htmlv->risk, ==, RISK_CAUTION);
    package_entry_free(htmlv);

    PackageEntry *secime = packages_parse_entry(kf, "Vivo", "com.vivo.secime.service");
    g_assert_nonnull(secime);
    g_assert_cmpint(secime->risk, ==, RISK_CAUTION);
    package_entry_free(secime);

    PackageEntry *tvrec = packages_parse_entry(kf, "AndroidTV", "com.google.android.tvrecommendations");
    g_assert_nonnull(tvrec);
    g_assert_true(packages_has_flag(tvrec->flags, "tv"));
    package_entry_free(tvrec);

    PackageEntry *wiko = packages_parse_entry(kf, "Wiko", "com.wiko.services");
    g_assert_nonnull(wiko);
    package_entry_free(wiko);

    g_key_file_free(kf);
}

int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/adb/parse_devices", test_parse_devices_output);
    g_test_add_func("/adb/parse_installed", test_parse_installed_packages);
    g_test_add_func("/adb/oem_matching", test_oem_matching_brand_priority);
    g_test_add_func("/adb/output_helpers", test_adb_output_helpers);
    g_test_add_func("/adb/extract_host", test_extract_host);
    g_test_add_func("/adb/parse_mdns_services", test_parse_mdns_services);
    g_test_add_func("/qr/encode", test_qr_encode);
    g_test_add_func("/packages/shared_and_flags", test_packages_shared_and_flags);
    g_test_add_func("/packages/rejects_garbage", test_packages_rejects_garbage);
    g_test_add_func("/packages/repo_ini", test_packages_repo_ini);
    g_test_add_func("/undo/round_trip", test_undo_round_trip);
    return g_test_run();
}
