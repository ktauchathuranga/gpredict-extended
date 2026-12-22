#include <glib.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <math.h>
#include <string.h>
#include <unistd.h>
#include <curl/curl.h>

#include "omm-elements.h"
#include "omm-import.h"
#include "orbital-source.h"
#include "orbital-source-scheduler.h"
#include "compat.h"
#include <gio/gio.h>

static void
test_csv_dynamic_columns_and_large_id(void)
{
    const gchar *csv =
        "OBJECT_NAME,NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY,CENTER_NAME,REF_FRAME,"
        "TIME_SYSTEM,MEAN_ELEMENT_THEORY,BSTAR\n"
        "\"Test, \"\"Quoted\"\" Satellite\",999999999,2024-01-02T03:04:05Z,15.5,"
        "0.001,45,120,240,10,EARTH,TEME,UTC,SGP4,\r\n";
    GPtrArray *issues = NULL;
    GPtrArray *elements;
    GError *error = NULL;
    OmmElements *record;

    elements = omm_elements_parse_celestrak_csv(csv, -1, &issues, &error);
    g_assert_no_error(error);
    g_assert_nonnull(elements);
    g_assert_cmpuint(elements->len, ==, 1);
    g_assert_cmpuint(issues->len, ==, 0);

    record = g_ptr_array_index(elements, 0);
    g_assert_cmpuint(record->norad_cat_id, ==, 999999999);
    g_assert_cmpstr(record->object_name, ==, "Test, \"Quoted\" Satellite");
    g_assert_cmpfloat(record->mean_motion, ==, 15.5);
    g_assert_nonnull(record->epoch);
    g_assert_false(record->has_bstar);

    g_ptr_array_unref(issues);
    g_ptr_array_unref(elements);
}

static void
test_csv_celestrak_defaults_and_bad_record(void)
{
    const gchar *csv =
        "NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "12345,2024-01-02T03:04:05,15,0.01,30,40,50,60\n"
        "1000000000,2024-01-02T03:04:05Z,15,0.01,30,40,50,60\n";
    GPtrArray *issues = NULL;
    GPtrArray *elements;
    GError *error = NULL;
    OmmElements *record;

    elements = omm_elements_parse_celestrak_csv(csv, -1, &issues, &error);
    g_assert_no_error(error);
    g_assert_nonnull(elements);
    g_assert_cmpuint(elements->len, ==, 1);
    g_assert_cmpuint(issues->len, ==, 1);

    record = g_ptr_array_index(elements, 0);
    g_assert_cmpuint(record->norad_cat_id, ==, 12345);
    g_assert_cmpfloat(record->inclination, ==, 30.0);

    g_ptr_array_unref(issues);
    g_ptr_array_unref(elements);
}

static void
test_csv_rejects_malformed_quoting(void)
{
    const gchar *csv = "NORAD_CAT_ID\n\"12345";
    GError *error = NULL;
    GPtrArray *records;

    records = omm_elements_parse_celestrak_csv(csv, -1, NULL, &error);
    g_assert_null(records);
    g_assert_error(error, g_quark_from_static_string("omm-elements-error"), 1);
    g_clear_error(&error);
}

static void
test_csv_catalogue_id_range(void)
{
    const gchar *csv =
        "NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "1,2024-01-02T03:04:05,15,0.01,30,40,50,60\n"
        "99999,2024-01-02T03:04:05,15,0.01,30,40,50,60\n"
        "100000,2024-01-02T03:04:05,15,0.01,30,40,50,60\n"
        "999999999,2024-01-02T03:04:05,15,0.01,30,40,50,60\n";
    const guint32 expected[] = {1, 99999, 100000, 999999999};
    GPtrArray *issues = NULL;
    GPtrArray *elements;
    GError *error = NULL;
    guint i;

    elements = omm_elements_parse_celestrak_csv(csv, -1, &issues, &error);
    g_assert_no_error(error);
    g_assert_nonnull(elements);
    g_assert_cmpuint(elements->len, ==, G_N_ELEMENTS(expected));
    g_assert_cmpuint(issues->len, ==, 0);

    for (i = 0; i < G_N_ELEMENTS(expected); i++)
    {
        OmmElements *record = g_ptr_array_index(elements, i);
        g_assert_cmpuint(record->norad_cat_id, ==, expected[i]);
    }

    g_ptr_array_unref(issues);
    g_ptr_array_unref(elements);
}

static OmmElements *
parse_single_omm(const gchar *csv)
{
    GPtrArray *records;
    GError *error = NULL;

    records = omm_elements_parse_celestrak_csv(csv, -1, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(records);
    g_assert_cmpuint(records->len, ==, 1);
    {
        OmmElements *elements = g_ptr_array_index(records, 0);
        g_ptr_array_index(records, 0) = NULL;
        g_ptr_array_unref(records);
        return elements;
    }
}

static void
test_key_file_roundtrip_and_sgp_adapter(void)
{
    const gchar *csv =
        "NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY,BSTAR,"
        "MEAN_MOTION_DOT,MEAN_MOTION_DDOT,ELEMENT_SET_NO,REV_AT_EPOCH\n"
        "987654321,2024-01-02T03:04:05.123456,15.2,0.001,51.6,100,200,300,"
        "-0.00004,0.0002,0.000003,12,1234\n";
    OmmElements *original = parse_single_omm(csv);
    OmmElements *loaded = NULL;
    GKeyFile *key_file = g_key_file_new();
    tle_t tle;
    GError *error = NULL;

    omm_elements_to_key_file(original, key_file, "OrbitalElements");
    g_assert_true(omm_elements_from_key_file(key_file, "OrbitalElements",
                                             &loaded, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(loaded->norad_cat_id, ==, 987654321);
    g_assert_cmpfloat(loaded->mean_motion_dot, ==, 0.0002);
    g_assert_cmpfloat(loaded->mean_motion_ddot, ==, 0.000003);
    g_assert_cmpint(g_date_time_compare(original->epoch, loaded->epoch), ==, 0);

    g_assert_true(omm_elements_to_tle(loaded, &tle, &error));
    g_assert_no_error(error);
    g_assert_cmpint(tle.catnr, ==, 987654321);
    g_assert_cmpfloat(tle.xndt2o, ==, 0.0001);
    g_assert_cmpfloat(tle.xndd6o, ==, 0.0000005);
    g_assert_cmpfloat(tle.xincl, ==, 51.6);
    g_assert_true(tle.has_julian_epoch);

    omm_elements_free(original);
    omm_elements_free(loaded);
    g_key_file_unref(key_file);
}

static void
test_import_add_update_and_preserve_metadata(void)
{
    const gchar *first_csv =
        "NORAD_CAT_ID,OBJECT_NAME,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "999999999,\"Synthetic, Satellite\",2024-01-02T03:04:05,15.0,0.01,"
        "30,40,50,60\n";
    const gchar *newer_csv =
        "NORAD_CAT_ID,OBJECT_NAME,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "999999999,\"Renamed Satellite\",2024-01-03T03:04:05,15.1,0.01,"
        "30,40,50,60\n";
    const gchar *older_csv =
        "NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "999999999,2024-01-01T03:04:05,14.9,0.01,30,40,50,60\n";
    GError *error = NULL;
    gchar *directory = g_dir_make_tmp("gpredict-omm-test-XXXXXX", &error);
    gchar *csv_path;
    gchar *sat_path;
    GKeyFile *key_file;
    OmmElements *elements = NULL;
    OmmImportSummary summary;
    GPtrArray *issues = NULL;
    gchar *nickname;
    gchar *website;
    gchar *custom;

    g_assert_no_error(error);
    g_assert_nonnull(directory);
    csv_path = g_build_filename(directory, "input.csv", NULL);
    sat_path = g_build_filename(directory, "999999999.sat", NULL);
    g_assert_true(g_file_set_contents(csv_path, first_csv, -1, &error));
    g_assert_no_error(error);

    g_assert_true(omm_import_celestrak_csv_file(csv_path, directory,
                                               &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.added, ==, 1);
    g_assert_cmpuint(summary.updated, ==, 0);
    g_assert_cmpuint(issues->len, ==, 0);
    g_ptr_array_unref(issues);

    key_file = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(key_file, sat_path,
                                            G_KEY_FILE_KEEP_COMMENTS, &error));
    g_assert_no_error(error);
    g_assert_false(g_key_file_has_key(key_file, "Satellite", "TLE1", NULL));
    g_assert_true(omm_elements_from_key_file(key_file, "OrbitalElements",
                                             &elements, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(elements->norad_cat_id, ==, 999999999);
    g_assert_cmpstr(elements->object_name, ==, "Synthetic, Satellite");
    omm_elements_free(elements);

    g_key_file_set_string(key_file, "Satellite", "NICKNAME", "User Nickname");
    g_key_file_set_string(key_file, "Satellite", "WEBSITE", "https://example.test");
    g_key_file_set_string(key_file, "UserData", "NOTE", "keep this");
    g_assert_true(g_key_file_save_to_file(key_file, sat_path, &error));
    g_assert_no_error(error);
    g_key_file_unref(key_file);

    g_assert_true(g_file_set_contents(csv_path, newer_csv, -1, &error));
    g_assert_no_error(error);
    g_assert_true(omm_import_celestrak_csv_file(csv_path, directory,
                                               &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.updated, ==, 1);
    g_ptr_array_unref(issues);

    key_file = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(key_file, sat_path, 0, &error));
    g_assert_no_error(error);
    nickname = g_key_file_get_string(key_file, "Satellite", "NICKNAME", &error);
    website = g_key_file_get_string(key_file, "Satellite", "WEBSITE", &error);
    custom = g_key_file_get_string(key_file, "UserData", "NOTE", &error);
    g_assert_no_error(error);
    g_assert_cmpstr(nickname, ==, "User Nickname");
    g_assert_cmpstr(website, ==, "https://example.test");
    g_assert_cmpstr(custom, ==, "keep this");
    g_free(nickname);
    g_free(website);
    g_free(custom);
    g_assert_true(omm_elements_from_key_file(key_file, "OrbitalElements",
                                             &elements, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(elements->mean_motion, ==, 15.1);
    omm_elements_free(elements);
    g_key_file_unref(key_file);

    g_assert_true(g_file_set_contents(csv_path, older_csv, -1, &error));
    g_assert_no_error(error);
    g_assert_true(omm_import_celestrak_csv_file(csv_path, directory,
                                               &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.unchanged, ==, 1);
    g_ptr_array_unref(issues);

    g_remove(sat_path);
    g_remove(csv_path);
    g_rmdir(directory);
    g_free(sat_path);
    g_free(csv_path);
    g_free(directory);
}

static void
test_import_epoch_priority_tiebreak_and_invalid_mixture(void)
{
    const gchar *first =
        "OBJECT_NAME,NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "First Provider Name,77777,2024-01-02T03:04:05Z,15.0,0.001,45,120,240,10\n";
    const gchar *better_tie =
        "OBJECT_NAME,NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "Conflicting Provider Name,77777,2024-01-02T03:04:05Z,16.0,0.001,45,120,240,10\n";
    const gchar *worse_tie =
        "OBJECT_NAME,NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "Other Name,77777,2024-01-02T03:04:05Z,17.0,0.001,45,120,240,10\n";
    const gchar *older =
        "OBJECT_NAME,NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "Older Name,77777,2023-01-02T03:04:05Z,18.0,0.001,45,120,240,10\n";
    const gchar *newer_mixed =
        "OBJECT_NAME,NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "Latest Provider Name,77777,2025-01-02T03:04:05Z,19.0,0.001,45,120,240,10\n"
        "Invalid ID,1000000000,2025-01-02T03:04:05Z,20.0,0.001,45,120,240,10\n";
    gchar *directory = g_dir_make_tmp("gpredict-epoch-priority-XXXXXX", NULL);
    gchar *path = g_build_filename(directory, "77777.sat", NULL);
    GKeyFile *stored = g_key_file_new();
    OmmImportSummary summary;
    GPtrArray *issues = NULL;
    GError *error = NULL;
    gchar *source_id;
    gchar *nickname;

    g_assert_true(omm_import_orbital_data(first, -1, OMM_FORMAT_CSV,
                                          directory, "provider-a", 10,
                                          &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.added, ==, 1);
    g_ptr_array_unref(issues);
    issues = NULL;

    g_assert_true(omm_import_orbital_data(better_tie, -1, OMM_FORMAT_CSV,
                                          directory, "provider-b", 1,
                                          &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.updated, ==, 1);
    g_ptr_array_unref(issues);
    issues = NULL;

    g_assert_true(omm_import_orbital_data(worse_tie, -1, OMM_FORMAT_CSV,
                                          directory, "provider-c", 20,
                                          &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.unchanged, ==, 1);
    g_ptr_array_unref(issues);
    issues = NULL;

    g_assert_true(omm_import_orbital_data(older, -1, OMM_FORMAT_CSV,
                                          directory, "provider-d", 0,
                                          &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.unchanged, ==, 1);
    g_ptr_array_unref(issues);
    issues = NULL;

    g_assert_true(omm_import_orbital_data(newer_mixed, -1, OMM_FORMAT_CSV,
                                          directory, "provider-e", 99,
                                          &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.updated, ==, 1);
    g_assert_cmpuint(summary.invalid, ==, 1);
    g_assert_cmpuint(summary.failed, ==, 0);
    g_ptr_array_unref(issues);

    g_assert_true(g_key_file_load_from_file(stored, path, G_KEY_FILE_NONE,
                                            &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(g_key_file_get_double(stored, "OrbitalElements",
                                            "MEAN_MOTION", &error), ==, 19.0);
    g_assert_no_error(error);
    source_id = g_key_file_get_string(stored, "OrbitalElements", "SOURCE_ID",
                                      &error);
    g_assert_no_error(error);
    nickname = g_key_file_get_string(stored, "Satellite", "NICKNAME", &error);
    g_assert_no_error(error);
    g_assert_cmpstr(source_id, ==, "provider-e");
    g_assert_cmpstr(nickname, ==, "First Provider Name");
    g_free(source_id);
    g_free(nickname);
    g_key_file_unref(stored);
    g_remove(path);
    g_rmdir(directory);
    g_free(path);
    g_free(directory);
}

static void
test_import_updates_legacy_tle_and_preserves_it(void)
{
    const gchar *line1 =
        "1 88888U          80275.98708465  .00073094  13844-3  66816-4 0     9";
    const gchar *line2 =
        "2 88888  72.8435 115.9689 0086731  52.6988 110.5714 16.05824518   103";
    const gchar *csv =
        "NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n"
        "88888,2024-01-02T03:04:05,16.0,0.0086731,72.8435,115.9689,"
        "52.6988,110.5714\n";
    GError *error = NULL;
    gchar *directory = g_dir_make_tmp("gpredict-omm-legacy-XXXXXX", &error);
    gchar *csv_path;
    gchar *sat_path;
    GKeyFile *key_file;
    OmmImportSummary summary;
    GPtrArray *issues = NULL;
    gchar *stored_line1;
    gchar *stored_line2;
    gchar *nickname;

    g_assert_no_error(error);
    g_assert_nonnull(directory);
    csv_path = g_build_filename(directory, "input.csv", NULL);
    sat_path = g_build_filename(directory, "88888.sat", NULL);
    key_file = g_key_file_new();
    g_key_file_set_string(key_file, "Satellite", "NAME", "Legacy satellite");
    g_key_file_set_string(key_file, "Satellite", "NICKNAME", "My satellite");
    g_key_file_set_string(key_file, "Satellite", "TLE1", line1);
    g_key_file_set_string(key_file, "Satellite", "TLE2", line2);
    g_assert_true(g_key_file_save_to_file(key_file, sat_path, &error));
    g_assert_no_error(error);
    g_key_file_unref(key_file);
    g_assert_true(g_file_set_contents(csv_path, csv, -1, &error));
    g_assert_no_error(error);

    g_assert_true(omm_import_celestrak_csv_file(csv_path, directory,
                                               &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.updated, ==, 1);
    g_assert_cmpuint(summary.failed, ==, 0);
    g_assert_cmpuint(issues->len, ==, 0);
    g_ptr_array_unref(issues);

    key_file = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(key_file, sat_path, 0, &error));
    g_assert_no_error(error);
    stored_line1 = g_key_file_get_string(key_file, "Satellite", "TLE1", &error);
    stored_line2 = g_key_file_get_string(key_file, "Satellite", "TLE2", &error);
    nickname = g_key_file_get_string(key_file, "Satellite", "NICKNAME", &error);
    g_assert_no_error(error);
    g_assert_cmpstr(stored_line1, ==, line1);
    g_assert_cmpstr(stored_line2, ==, line2);
    g_assert_cmpstr(nickname, ==, "My satellite");
    g_free(stored_line1);
    g_free(stored_line2);
    g_free(nickname);
    g_key_file_unref(key_file);

    g_remove(sat_path);
    g_remove(csv_path);
    g_rmdir(directory);
    g_free(sat_path);
    g_free(csv_path);
    g_free(directory);
}

static void
assert_omm_propagation_matches_tle(const gchar *name,
                                   const gchar *line1,
                                   const gchar *line2)
{
    gchar tle_lines[3][80] = {{0}};
    tle_t parsed_tle = {0};
    OmmElements elements = {0};
    sat_t legacy_sat = {0};
    sat_t omm_sat = {0};
    gdouble seconds;
    gint64 unix_seconds;
    gint64 microseconds;
    GDateTime *epoch;
    const gdouble times[] = {0.0, 360.0, 1440.0};
    guint i;
    GError *error = NULL;

    g_strlcpy(tle_lines[0], name, sizeof(tle_lines[0]));
    g_strlcpy(tle_lines[1], line1, sizeof(tle_lines[1]));
    g_strlcpy(tle_lines[2], line2, sizeof(tle_lines[2]));
    g_assert_cmpint(Get_Next_Tle_Set(tle_lines, &parsed_tle), ==, 1);

    seconds = (Julian_Date_of_Epoch(parsed_tle.epoch) - 2440587.5) * 86400.0;
    unix_seconds = (gint64) floor(seconds);
    microseconds = (gint64) llround((seconds - floor(seconds)) * 1000000.0);
    if (microseconds == 1000000)
    {
        unix_seconds++;
        microseconds = 0;
    }
    epoch = g_date_time_new_from_unix_utc(unix_seconds);
    elements.epoch = g_date_time_add(epoch, microseconds);
    g_date_time_unref(epoch);
    elements.norad_cat_id = (guint32) parsed_tle.catnr;
    elements.center_name = g_strdup("EARTH");
    elements.ref_frame = g_strdup("TEME");
    elements.time_system = g_strdup("UTC");
    elements.mean_element_theory = g_strdup("SGP4");
    elements.mean_motion = parsed_tle.xno;
    elements.eccentricity = parsed_tle.eo;
    elements.inclination = parsed_tle.xincl;
    elements.ra_of_asc_node = parsed_tle.xnodeo;
    elements.arg_of_pericenter = parsed_tle.omegao;
    elements.mean_anomaly = parsed_tle.xmo;
    elements.bstar = parsed_tle.bstar;
    elements.has_bstar = TRUE;
    elements.mean_motion_dot = parsed_tle.xndt2o * 2.0;
    elements.has_mean_motion_dot = TRUE;
    elements.mean_motion_ddot = parsed_tle.xndd6o * 6.0;
    elements.has_mean_motion_ddot = TRUE;

    legacy_sat.tle = parsed_tle;
    g_assert_true(omm_elements_to_tle(&elements, &omm_sat.tle, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(fabs(legacy_sat.tle.epoch -
                           omm_sat.tle.epoch), <, 1.0e-5);
    select_ephemeris(&legacy_sat);
    select_ephemeris(&omm_sat);

    for (i = 0; i < G_N_ELEMENTS(times); i++)
    {
        if (legacy_sat.flags & DEEP_SPACE_EPHEM_FLAG)
        {
            SDP4(&legacy_sat, times[i]);
            SDP4(&omm_sat, times[i]);
        }
        else
        {
            SGP4(&legacy_sat, times[i]);
            SGP4(&omm_sat, times[i]);
        }
        g_assert_cmpfloat(fabs(legacy_sat.pos.x - omm_sat.pos.x), <, 1.0e-5);
        g_assert_cmpfloat(fabs(legacy_sat.pos.y - omm_sat.pos.y), <, 1.0e-5);
        g_assert_cmpfloat(fabs(legacy_sat.pos.z - omm_sat.pos.z), <, 1.0e-5);
        g_assert_cmpfloat(fabs(legacy_sat.vel.x - omm_sat.vel.x), <, 1.0e-6);
        g_assert_cmpfloat(fabs(legacy_sat.vel.y - omm_sat.vel.y), <, 1.0e-6);
        g_assert_cmpfloat(fabs(legacy_sat.vel.z - omm_sat.vel.z), <, 1.0e-6);
    }

    g_date_time_unref(elements.epoch);
    g_free(elements.center_name);
    g_free(elements.ref_frame);
    g_free(elements.time_system);
    g_free(elements.mean_element_theory);
}

static void
test_omm_sgp4_sdp4_numerical_equivalence(void)
{
    assert_omm_propagation_matches_tle(
        "TEST SAT SGP 001",
        "1 88888U          80275.98708465  .00073094  13844-3  66816-4 0     9",
        "2 88888  72.8435 115.9689 0086731  52.6988 110.5714 16.05824518   103");
    assert_omm_propagation_matches_tle(
        "TEST SAT SDP 001",
        "1 11801U          80230.29629788  .01431103  00000-0  14311-1 0     2",
        "2 11801  46.7916 230.4354 7318036  47.4722  10.4117  2.28537848     2");
}

static void
test_json_xml_kvn_format_support(void)
{
    const gchar *json =
        "[{\"OBJECT_NAME\":\"JSON SAT\",\"NORAD_CAT_ID\":999999999,"
        "\"EPOCH\":\"2024-01-02T03:04:05Z\",\"MEAN_MOTION\":15.5,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":120,\"ARG_OF_PERICENTER\":240,"
        "\"MEAN_ANOMALY\":10,\"CENTER_NAME\":\"EARTH\",\"REF_FRAME\":\"TEME\","
        "\"TIME_SYSTEM\":\"UTC\",\"MEAN_ELEMENT_THEORY\":\"SGP4\"}]";
    const gchar *xml =
        "<?xml version=\"1.0\"?><omm xmlns=\"urn:ccsds:schema:urn\"><record>"
        "<OBJECT_NAME>XML SAT</OBJECT_NAME><NORAD_CAT_ID>999999998</NORAD_CAT_ID>"
        "<EPOCH>2024-01-02T03:04:05Z</EPOCH><MEAN_MOTION>15.5</MEAN_MOTION>"
        "<ECCENTRICITY>0.001</ECCENTRICITY><INCLINATION>45</INCLINATION>"
        "<RA_OF_ASC_NODE>120</RA_OF_ASC_NODE><ARG_OF_PERICENTER>240</ARG_OF_PERICENTER>"
        "<MEAN_ANOMALY>10</MEAN_ANOMALY><CENTER_NAME>EARTH</CENTER_NAME>"
        "<REF_FRAME>TEME</REF_FRAME><TIME_SYSTEM>UTC</TIME_SYSTEM>"
        "<MEAN_ELEMENT_THEORY>SGP4</MEAN_ELEMENT_THEORY></record></omm>";
    const gchar *kvn =
        "CCSDS_OMM_VERS = 2.0\n"
        "OBJECT_NAME = KVN SAT\n"
        "NORAD_CAT_ID = 999999997\n"
        "EPOCH = 2024-01-02T03:04:05Z\n"
        "MEAN_MOTION = 15.5\n"
        "ECCENTRICITY = 0.001\n"
        "INCLINATION = 45\n"
        "RA_OF_ASC_NODE = 120\n"
        "ARG_OF_PERICENTER = 240\n"
        "MEAN_ANOMALY = 10\n"
        "CENTER_NAME = EARTH\n"
        "REF_FRAME = TEME\n"
        "TIME_SYSTEM = UTC\n"
        "MEAN_ELEMENT_THEORY = SGP4\n";
    const gchar *tle =
        "Legacy satellite\n"
        "1 88888U          80275.98708465  .00073094  13844-3  66816-4 0     9\n"
        "2 88888  72.8435 115.9689 0086731  52.6988 110.5714 16.05824518   103\n";
    GPtrArray *records;
    GPtrArray *issues = NULL;
    GError *error = NULL;

    g_assert_cmpint(omm_elements_detect_format(json, -1), ==, OMM_FORMAT_JSON);
    g_assert_cmpint(omm_elements_detect_format(xml, -1), ==, OMM_FORMAT_XML);
    g_assert_cmpint(omm_elements_detect_format(kvn, -1), ==, OMM_FORMAT_KVN);
    g_assert_cmpint(omm_elements_detect_format(tle, -1), ==, OMM_FORMAT_TLE);

    records = omm_elements_parse(json, -1, OMM_FORMAT_UNKNOWN, &issues, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(records->len, ==, 1);
    g_assert_cmpuint(((OmmElements *) g_ptr_array_index(records, 0))->norad_cat_id,
                     ==, 999999999);
    g_assert_cmpuint(issues->len, ==, 0);
    g_ptr_array_unref(issues);
    g_ptr_array_unref(records);

    records = omm_elements_parse(tle, -1, OMM_FORMAT_UNKNOWN, &issues, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(records->len, ==, 1);
    g_assert_cmpuint(((OmmElements *) g_ptr_array_index(records, 0))->norad_cat_id,
                     ==, 88888);
    g_assert_cmpint(g_date_time_get_year(
                        ((OmmElements *) g_ptr_array_index(records, 0))->epoch),
                    ==, 1980);
    g_ptr_array_unref(issues);
    g_ptr_array_unref(records);

    records = omm_elements_parse(xml, -1, OMM_FORMAT_UNKNOWN, &issues, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(records->len, ==, 1);
    g_assert_cmpuint(((OmmElements *) g_ptr_array_index(records, 0))->norad_cat_id,
                     ==, 999999998);
    g_assert_cmpuint(issues->len, ==, 0);
    g_ptr_array_unref(issues);
    g_ptr_array_unref(records);

    records = omm_elements_parse(kvn, -1, OMM_FORMAT_UNKNOWN, &issues, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(records->len, ==, 1);
    g_assert_cmpuint(((OmmElements *) g_ptr_array_index(records, 0))->norad_cat_id,
                     ==, 999999997);
    g_assert_cmpuint(issues->len, ==, 0);
    g_ptr_array_unref(issues);
    g_ptr_array_unref(records);
}

static void
test_builtin_orbital_sources(void)
{
    GPtrArray *sources = orbital_sources_load();
    guint i;
    gboolean celestrak = FALSE;
    gboolean amsat = FALSE;

    g_assert_cmpuint(sources->len, >=, 2);
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *source = g_ptr_array_index(sources, i);
        g_assert_nonnull(source->id);
        g_assert_nonnull(source->url);
        g_assert_true(g_str_has_prefix(source->url, "https://"));
        if (g_str_equal(source->id, "builtin-celestrak-active"))
        {
            celestrak = TRUE;
            g_assert_cmpstr(source->format, ==, "json");
            g_assert_true(g_str_has_prefix(source->url,
                                           "https://celestrak.org/NORAD/elements/"));
        }
        if (g_str_equal(source->id, "builtin-amsat-tle"))
        {
            amsat = TRUE;
            g_assert_cmpstr(source->format, ==, "tle");
            g_assert_cmpstr(source->url, ==,
                            "https://www.amsat.org/tle/current/nasabare.txt");
        }
    }
    g_assert_true(celestrak);
    g_assert_true(amsat);
    g_assert_cmpuint(orbital_sources_load_auto_interval(), >=, 300);
    g_ptr_array_unref(sources);
}

static void
test_source_configuration_priority_and_cache(void)
{
    GPtrArray *sources = g_ptr_array_new_with_free_func(
        (GDestroyNotify) orbital_source_free);
    OrbitalSource *first = g_new0(OrbitalSource, 1);
    OrbitalSource *second = g_new0(OrbitalSource, 1);
    GError *error = NULL;

    first->id = g_strdup("custom-first");
    first->name = g_strdup("First");
    first->url = g_strdup("https://example.test/data.json");
    first->format = g_strdup("json");
    first->enabled = TRUE;
    first->priority = 50;
    second->id = g_strdup("custom-second");
    second->name = g_strdup("Second");
    second->url = g_strdup("https://example.test/data.tle");
    second->format = g_strdup("tle");
    second->enabled = FALSE;
    second->priority = 10;
    second->etag = g_strdup("\"fixture-etag\"");
    g_ptr_array_add(sources, first);
    g_ptr_array_add(sources, second);

    g_assert_true(orbital_sources_save_auto_interval(3600, TRUE, &error));
    g_assert_no_error(error);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(orbital_sources_load_auto_interval(), ==, 3600);
    g_assert_true(orbital_sources_load_auto_enabled());

    g_ptr_array_unref(sources);
}

static void
test_malformed_orbital_format_responses(void)
{
    const gchar *bad_json = "[{\"NORAD_CAT_ID\":";
    const gchar *bad_xml = "<omm><record><NORAD_CAT_ID>12345";
    const gchar *bad_kvn =
        "NORAD_CAT_ID = not-a-number\n"
        "EPOCH = not-an-epoch\n";
    const gchar *bad_tle =
        "Invalid satellite\n"
        "1 12345U invalid\n"
        "2 12345 invalid\n";
    const gchar *responses[] = {bad_json, bad_xml, bad_kvn, bad_tle};
    const OmmFormat formats[] = {
        OMM_FORMAT_JSON, OMM_FORMAT_XML, OMM_FORMAT_KVN, OMM_FORMAT_TLE
    };
    guint i;

    for (i = 0; i < G_N_ELEMENTS(responses); i++)
    {
        GError *error = NULL;
        GPtrArray *records = omm_elements_parse(responses[i], -1, formats[i],
                                                NULL, &error);
        g_assert_true(records == NULL || records->len == 0);
        if (records != NULL)
            g_ptr_array_unref(records);
        if (error == NULL)
            g_test_message("Parser returned no records for malformed format %u",
                           formats[i]);
        else
            g_clear_error(&error);
    }
}

static void
test_large_json_dataset(void)
{
    GString *json = g_string_new("[");
    guint i;
    GPtrArray *records;
    GPtrArray *issues = NULL;
    GError *error = NULL;
    gint64 start = g_get_monotonic_time();

    for (i = 0; i < 10000; i++)
    {
        if (i != 0)
            g_string_append_c(json, ',');
        g_string_append_printf(
            json,
            "{\"NORAD_CAT_ID\":%u,\"EPOCH\":\"2024-01-02T03:04:05Z\","
            "\"MEAN_MOTION\":15.0,\"ECCENTRICITY\":0.001,"
            "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":120,"
            "\"ARG_OF_PERICENTER\":240,\"MEAN_ANOMALY\":10}",
            100000 + i);
    }
    g_string_append_c(json, ']');
    records = omm_elements_parse_json(json->str, (gssize) json->len,
                                      &issues, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(records->len, ==, 10000);
    g_assert_cmpuint(issues->len, ==, 0);
    g_assert_cmpint(g_get_monotonic_time() - start,
                    <, 30000000);
    g_ptr_array_unref(issues);
    g_ptr_array_unref(records);
    g_string_free(json, TRUE);
}

static void
append_performance_csv(GString *csv, gdouble mean_motion, gboolean duplicate)
{
    guint i;
    g_string_append(csv,
        "NORAD_CAT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,"
        "RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY\n");
    for (i = 0; i < 10000; i++)
    {
        g_string_append_printf(csv,
            "%u,2024-01-02T03:04:05Z,%.1f,0.001,45,120,240,10\n",
            100000 + i, mean_motion);
    }
    if (duplicate)
        g_string_append_printf(csv,
            "100000,2024-01-02T03:04:05Z,%.1f,0.001,45,120,240,10\n",
            mean_motion);
}

static void
test_large_multi_source_import_pipeline(void)
{
    gchar *directory = g_dir_make_tmp("gpredict-import-10k-XXXXXX", NULL);
    GString *first_csv = g_string_new(NULL);
    GString *second_csv = g_string_new(NULL);
    OmmImportSummary first_summary;
    OmmImportSummary second_summary;
    GPtrArray *issues = NULL;
    GError *error = NULL;
    GKeyFile *stored;
    gchar *path;
    gchar *priority;
    gint64 started = g_get_monotonic_time();
    guint i;

    g_assert_nonnull(directory);
    append_performance_csv(first_csv, 15.0, TRUE);
    append_performance_csv(second_csv, 15.1, TRUE);
    g_assert_true(omm_import_orbital_data(first_csv->str, first_csv->len,
                                          OMM_FORMAT_CSV, directory,
                                          "provider-high-priority", 10,
                                          &first_summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(first_summary.records, ==, 10000);
    g_assert_cmpuint(first_summary.added, ==, 10000);
    g_assert_cmpuint(first_summary.duplicates, ==, 1);
    g_ptr_array_unref(issues);
    issues = NULL;

    g_assert_true(omm_import_orbital_data(second_csv->str, second_csv->len,
                                          OMM_FORMAT_CSV, directory,
                                          "provider-lower-priority", 1,
                                          &second_summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(second_summary.records, ==, 10000);
    g_assert_cmpuint(second_summary.updated, ==, 10000);
    g_assert_cmpuint(second_summary.duplicates, ==, 1);
    g_ptr_array_unref(issues);

    path = g_build_filename(directory, "100000.sat", NULL);
    stored = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(stored, path, G_KEY_FILE_NONE,
                                            &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(g_key_file_get_double(stored, "OrbitalElements",
                                            "MEAN_MOTION", &error), ==, 15.1);
    g_assert_no_error(error);
    priority = g_key_file_get_string(stored, "OrbitalElements",
                                     "SOURCE_ID", &error);
    g_assert_no_error(error);
    g_assert_cmpstr(priority, ==, "provider-lower-priority");
    g_free(priority);
    g_key_file_unref(stored);
    g_free(path);
    g_test_message("20,000 persisted source records processed in %.3f seconds",
                   (gdouble) (g_get_monotonic_time() - started) / 1000000.0);

    for (i = 0; i < 10000; i++)
    {
        path = g_strdup_printf("%s/%u.sat", directory, 100000 + i);
        g_remove(path);
        g_free(path);
    }
    g_rmdir(directory);
    g_free(directory);
    g_string_free(first_csv, TRUE);
    g_string_free(second_csv, TRUE);
}

static gpointer
cancel_after_delay(gpointer user_data)
{
    g_usleep(100000);
    g_cancellable_cancel(G_CANCELLABLE(user_data));
    return NULL;
}

static gpointer
cancel_during_retry(gpointer user_data)
{
    g_usleep(20000);
    g_cancellable_cancel(G_CANCELLABLE(user_data));
    return NULL;
}

static void
test_mock_http_download(void)
{
    gchar *directory;
    gchar *server;
    gchar *port_file;
    gchar *error_count_file;
    gchar *script =
        "import http.server, socketserver, sys, time, urllib.parse\n"
        "attempts=0\n"
        "errors={'503':0,'500':0,'cancel':0,'timeout':0}\n"
        "class H(http.server.BaseHTTPRequestHandler):\n"
        " def do_GET(self):\n"
        "  path=urllib.parse.urlsplit(self.path).path\n"
        "  if path == '/redirect':\n"
        "   self.send_response(302); self.send_header('Location','/data'); self.end_headers(); return\n"
        "  if path == '/redirect-301':\n"
        "   self.send_response(301); self.send_header('Location','/data'); self.end_headers(); return\n"
        "  if path == '/redirect-other-host':\n"
        "   port=self.server.server_address[1]\n"
        "   self.send_response(302); self.send_header('Location',f'http://localhost:{port}/data'); self.end_headers(); return\n"
        "  if path == '/data':\n"
        "   body=b'[{' + b'\"NORAD_CAT_ID\":12345' + b'}]'; self.send_response(200); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body); return\n"
        "  if path == '/server-error':\n"
        "   errors['503']+=1; open(sys.argv[2],'w').write('503:'+str(errors['503']))\n"
        "   self.send_response(503); self.end_headers(); return\n"
        "  if path == '/internal-error':\n"
        "   errors['500']+=1; open(sys.argv[2],'w').write('500:'+str(errors['500']))\n"
        "   self.send_response(500); self.end_headers(); return\n"
        "  if path == '/cancel-retry':\n"
        "   errors['cancel']+=1; open(sys.argv[2],'w').write('cancel:'+str(errors['cancel']))\n"
        "   self.send_response(503); self.end_headers(); return\n"
        "  if path == '/response-timeout':\n"
        "   errors['timeout']+=1; open(sys.argv[2],'w').write('timeout:'+str(errors['timeout']))\n"
        "   time.sleep(2); return\n"
        "  if path == '/html':\n"
        "   body=b'<html>provider login page</html>'; self.send_response(200); self.send_header('Content-Type','text/html; charset=utf-8'); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body); return\n"
        "  if path == '/retry':\n"
        "   global attempts\n"
        "   attempts += 1\n"
        "   if attempts < 3: self.send_response(503); self.end_headers(); return\n"
        "   body=b'[{\"NORAD_CAT_ID\":12345}]'; self.send_response(200); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body); return\n"
        "  if path == '/missing':\n"
        "   self.send_response(404); self.end_headers(); return\n"
        "  if path == '/bad-request':\n"
        "   self.send_response(400); self.end_headers(); return\n"
        "  if path == '/empty':\n"
        "   self.send_response(200); self.end_headers(); return\n"
        "  if path == '/slow':\n"
        "   time.sleep(2); body=b'[{}]'; self.send_response(200); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body); return\n"
        "  if path == '/slow-drip':\n"
        "   self.send_response(200); self.end_headers()\n"
        "   try:\n"
        "    for _ in range(20): self.wfile.write(b'x'); self.wfile.flush(); time.sleep(.4)\n"
        "   except BrokenPipeError: pass\n"
        "   return\n"
        "  if self.headers.get('If-Modified-Since') == 'Wed, 21 Oct 2015 07:28:00 GMT':\n"
        "   self.send_response(304); self.send_header('Last-Modified','Wed, 21 Oct 2015 07:28:00 GMT'); self.end_headers(); return\n"
        "  if self.headers.get('If-None-Match') == '\"fixture-etag\"':\n"
        "   self.send_response(304); self.send_header('ETag','\"fixture-etag\"'); self.end_headers(); return\n"
        "  body=b'[{' + b'\"NORAD_CAT_ID\":12345' + b'}]'\n"
        "  self.send_response(200); self.send_header('ETag','\"fixture-etag\"'); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body)\n"
        " def log_message(self,*a): pass\n"
        "s=socketserver.ThreadingTCPServer(('127.0.0.1',0),H)\n"
        "open(sys.argv[1],'w').write(str(s.server_address[1]))\n"
        "s.serve_forever()\n";
    gchar *argv[5];
    GSubprocess *process = NULL;
    GError *error = NULL;
    gchar *port_text = NULL;
    gchar *error_count = NULL;
    GThread *cancel_thread;
    GCancellable *cancellable;
    guint attempts;
    gchar *url;
    OrbitalSource *source;
    OrbitalDownloadResult *download = NULL;

    if (!g_test_subprocess())
    {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC,
                               G_TEST_SUBPROCESS_DEFAULT);
        g_test_trap_assert_passed();
        return;
    }

    directory = g_dir_make_tmp("gpredict-http-test-XXXXXX", NULL);
    server = g_build_filename(directory, "server.py", NULL);
    port_file = g_build_filename(directory, "port", NULL);
    error_count_file = g_build_filename(directory, "error-count", NULL);
    source = g_new0(OrbitalSource, 1);
    argv[0] = (gchar *) "python3";
    argv[1] = server;
    argv[2] = port_file;
    argv[3] = error_count_file;
    argv[4] = NULL;

    g_assert_true(g_file_set_contents(server, script, -1, &error));
    g_assert_no_error(error);
    process = g_subprocess_newv((const gchar *const *) argv,
                                G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);

    for (attempts = 0; attempts < 100; attempts++)
    {
        g_usleep(10000);
        if (g_file_get_contents(port_file, &port_text, NULL, NULL))
            break;
    }
    g_assert_nonnull(port_text);
    {
        gchar *proxy_url = g_strdup_printf("http://localhost:%s",
                                           g_strstrip(port_text));
        g_setenv("http_proxy", proxy_url, TRUE);
        g_setenv("NO_PROXY", "127.0.0.1,localhost", TRUE);
        g_setenv("no_proxy", "127.0.0.1,localhost", TRUE);
        g_free(proxy_url);
    }
    url = g_strdup_printf("http://127.0.0.1:%s/data.json",
                          g_strstrip(port_text));
    source->id = g_strdup("mock");
    source->name = g_strdup("Mock");
    source->url = url;
    source->format = g_strdup("json");
    source->enabled = TRUE;

    g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                               &error));
    g_assert_no_error(error);
    g_assert_cmpuint(download->http_status, ==, 200);
    g_assert_cmpstr(download->etag, ==, "\"fixture-etag\"");
    orbital_download_result_free(download);

    g_free(source->etag);
    source->etag = g_strdup("\"fixture-etag\"");
    g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                               &error));
    g_assert_no_error(error);
    g_assert_true(download->not_modified);
    orbital_download_result_free(download);
    g_clear_pointer(&source->etag, g_free);
    source->last_modified = g_strdup("Wed, 21 Oct 2015 07:28:00 GMT");
    g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                               &error));
    g_assert_no_error(error);
    g_assert_true(download->not_modified);
    g_assert_cmpstr(download->last_modified, ==,
                    "Wed, 21 Oct 2015 07:28:00 GMT");
    orbital_download_result_free(download);
    g_clear_pointer(&source->last_modified, g_free);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/missing",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 3);
    g_clear_error(&error);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/internal-error",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 3);
    g_clear_error(&error);
    g_assert_true(g_file_get_contents(error_count_file, &error_count, NULL,
                                      &error));
    g_assert_no_error(error);
    g_assert_cmpstr(error_count, ==, "500:3");
    g_clear_pointer(&error_count, g_free);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/html",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 5);
    g_assert_nonnull(strstr(error->message, "Unexpected response content type"));
    g_clear_error(&error);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/response-timeout",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_assert_nonnull(strstr(error->message, "Timeout"));
    g_assert_nonnull(strstr(error->message, "response timeout"));
    g_clear_error(&error);
    g_assert_true(g_file_get_contents(error_count_file, &error_count, NULL,
                                      &error));
    g_assert_no_error(error);
    g_assert_cmpstr(error_count, ==, "timeout:3");
    g_clear_pointer(&error_count, g_free);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/slow-drip",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_assert_nonnull(strstr(error->message, "overall operation timeout"));
    g_clear_error(&error);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/cancel-retry",
                                  g_strstrip(port_text));
    cancellable = g_cancellable_new();
    cancel_thread = g_thread_new("cancel-retry", cancel_during_retry,
                                 cancellable);
    g_assert_false(orbital_source_download_sync(source, cancellable, &download,
                                                &error));
    g_thread_join(cancel_thread);
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_clear_error(&error);
    g_object_unref(cancellable);
    g_assert_true(g_file_get_contents(error_count_file, &error_count, NULL,
                                      &error));
    g_assert_no_error(error);
    g_assert_cmpstr(error_count, ==, "cancel:1");
    g_clear_pointer(&error_count, g_free);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/retry",
                                  g_strstrip(port_text));
    g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                               &error));
    g_assert_no_error(error);
    g_assert_cmpuint(download->http_status, ==, 200);
    orbital_download_result_free(download);

    {
        g_free(source->url);
        source->url = g_strdup("http://orbital-proxy-fixture.invalid/data");
        g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                                   &error));
        g_assert_no_error(error);
        g_assert_cmpuint(download->http_status, ==, 200);
        orbital_download_result_free(download);
    }

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/empty",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 4);
    g_clear_error(&error);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/redirect",
                                  g_strstrip(port_text));
    g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                               &error));
    g_assert_no_error(error);
    g_assert_cmpuint(download->http_status, ==, 200);
    orbital_download_result_free(download);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/redirect-301",
                                  g_strstrip(port_text));
    g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                               &error));
    g_assert_no_error(error);
    g_assert_cmpuint(download->http_status, ==, 200);
    orbital_download_result_free(download);

    g_free(source->url);
    source->url = g_strdup_printf(
        "http://127.0.0.1:%s/redirect-other-host", g_strstrip(port_text));
    g_assert_true(orbital_source_download_sync(source, NULL, &download,
                                               &error));
    g_assert_no_error(error);
    g_assert_cmpuint(download->http_status, ==, 200);
    orbital_download_result_free(download);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/bad-request",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 3);
    g_clear_error(&error);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/server-error",
                                  g_strstrip(port_text));
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 3);
    g_clear_error(&error);
    g_assert_true(g_file_get_contents(error_count_file, &error_count, NULL,
                                      &error));
    g_assert_no_error(error);
    g_assert_cmpstr(error_count, ==, "503:3");
    g_clear_pointer(&error_count, g_free);

    g_free(source->url);
    source->url = g_strdup_printf("http://127.0.0.1:%s/slow",
                                  g_strstrip(port_text));
    cancellable = g_cancellable_new();
    cancel_thread = g_thread_new("cancel-download", cancel_after_delay,
                                 cancellable);
    g_assert_false(orbital_source_download_sync(source, cancellable, &download,
                                                &error));
    g_thread_join(cancel_thread);
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_clear_error(&error);
    g_object_unref(cancellable);

    g_subprocess_force_exit(process);
    g_subprocess_wait(process, NULL, NULL);
    g_object_unref(process);
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_clear_error(&error);
    g_free(port_text);
    orbital_source_free(source);
    g_remove(server);
    g_remove(port_file);
    g_remove(error_count_file);
    g_rmdir(directory);
    g_free(server);
    g_free(port_file);
    g_free(error_count_file);
    g_free(directory);
}

static void
test_tcp_connection_timeout_classification(void)
{
    const gchar *script =
        "import socket,sys,time\n"
        "listener=socket.socket(); listener.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)\n"
        "listener.bind(('127.0.0.1',0)); listener.listen(0)\n"
        "client=socket.socket(); client.connect(listener.getsockname())\n"
        "open(sys.argv[1],'w').write(str(listener.getsockname()[1]))\n"
        "time.sleep(12)\n";
    gchar *directory = g_dir_make_tmp("gpredict-connect-timeout-XXXXXX",
                                      NULL);
    gchar *script_path = g_build_filename(directory, "backlog.py", NULL);
    gchar *port_path = g_build_filename(directory, "port", NULL);
    gchar *argv[] = {(gchar *) "python3", script_path, port_path, NULL};
    GSubprocess *process;
    GError *error = NULL;
    gchar *port = NULL;
    OrbitalSource *source = g_new0(OrbitalSource, 1);
    OrbitalDownloadResult *download = NULL;
    gint64 started;
    gdouble elapsed;
    guint attempt;

    g_assert_true(g_file_set_contents(script_path, script, -1, &error));
    g_assert_no_error(error);
    process = g_subprocess_newv((const gchar *const *) argv,
                                G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);
    for (attempt = 0; attempt < 100; attempt++)
    {
        g_usleep(10000);
        if (g_file_get_contents(port_path, &port, NULL, NULL))
            break;
    }
    g_assert_nonnull(port);

    source->id = g_strdup("connect-timeout");
    source->name = g_strdup("TCP backlog fixture");
    source->url = g_strdup_printf("http://127.0.0.1:%s/data",
                                  g_strstrip(port));
    source->format = g_strdup("json");
    started = g_get_monotonic_time();
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    elapsed = (gdouble) (g_get_monotonic_time() - started) / G_USEC_PER_SEC;
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_assert_nonnull(strstr(error->message, "TCP connection timeout"));
    g_assert_cmpfloat(elapsed, >=, 2.5);
    g_assert_cmpfloat(elapsed, <, 5.0);
    g_clear_error(&error);

    g_subprocess_force_exit(process);
    g_subprocess_wait(process, NULL, NULL);
    g_object_unref(process);
    orbital_source_free(source);
    g_free(port);
    g_remove(script_path);
    g_remove(port_path);
    g_rmdir(directory);
    g_free(script_path);
    g_free(port_path);
    g_free(directory);
}

static void
test_tls_handshake_timeout_classification(void)
{
    const gchar *script =
        "import socket,sys,threading,time\n"
        "server=socket.socket(); server.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)\n"
        "server.bind(('127.0.0.1',0)); server.listen(10)\n"
        "open(sys.argv[1],'w').write(str(server.getsockname()[1]))\n"
        "def accept_connections():\n"
        " while True:\n"
        "  client,_=server.accept()\n"
        "  def hold(connection): time.sleep(8); connection.close()\n"
        "  threading.Thread(target=hold,args=(client,),daemon=True).start()\n"
        "threading.Thread(target=accept_connections,daemon=True).start()\n"
        "time.sleep(20)\n";
    gchar *directory = g_dir_make_tmp("gpredict-tls-timeout-XXXXXX", NULL);
    gchar *script_path = g_build_filename(directory, "tls.py", NULL);
    gchar *port_path = g_build_filename(directory, "port", NULL);
    gchar *argv[] = {(gchar *) "python3", script_path, port_path, NULL};
    GSubprocess *process;
    GError *error = NULL;
    gchar *port = NULL;
    OrbitalSource *source = g_new0(OrbitalSource, 1);
    OrbitalDownloadResult *download = NULL;
    gint64 started;
    gdouble elapsed;
    guint attempt;

    g_assert_true(g_file_set_contents(script_path, script, -1, &error));
    g_assert_no_error(error);
    process = g_subprocess_newv((const gchar *const *) argv,
                                G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);
    for (attempt = 0; attempt < 100; attempt++)
    {
        g_usleep(10000);
        if (g_file_get_contents(port_path, &port, NULL, NULL))
            break;
    }
    g_assert_nonnull(port);

    source->id = g_strdup("tls-timeout");
    source->name = g_strdup("TLS handshake timeout fixture");
    source->url = g_strdup_printf("https://127.0.0.1:%s/data",
                                  g_strstrip(port));
    source->format = g_strdup("json");
    started = g_get_monotonic_time();
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    elapsed = (gdouble) (g_get_monotonic_time() - started) / G_USEC_PER_SEC;
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_assert_nonnull(strstr(error->message, "TLS handshake timeout"));
    g_assert_cmpfloat(elapsed, >=, 2.5);
    g_assert_cmpfloat(elapsed, <, 5.0);
    g_clear_error(&error);

    g_subprocess_force_exit(process);
    g_subprocess_wait(process, NULL, NULL);
    g_object_unref(process);
    orbital_source_free(source);
    g_free(port);
    g_remove(script_path);
    g_remove(port_path);
    g_rmdir(directory);
    g_free(script_path);
    g_free(port_path);
    g_free(directory);
}

typedef struct
{
    guint calls;
} ResolverTimeoutFixture;

static gboolean
resolver_timeout_fixture(const gchar *host, guint attempt, gpointer user_data)
{
    ResolverTimeoutFixture *fixture = user_data;

    g_assert_cmpstr(host, ==, "dns-timeout.test");
    g_assert_cmpuint(attempt, <, 3);
    fixture->calls++;
    return TRUE;
}

static void
test_dns_resolution_timeout_classification(void)
{
    ResolverTimeoutFixture fixture = {0};
    OrbitalSource *source = g_new0(OrbitalSource, 1);
    OrbitalDownloadResult *download = NULL;
    GError *error = NULL;

    source->id = g_strdup("dns-timeout");
    source->name = g_strdup("Injected DNS timeout");
    source->url = g_strdup("http://dns-timeout.test/orbital-data");
    source->format = g_strdup("json");
    orbital_source_set_resolver_test_hook(resolver_timeout_fixture, &fixture);
    g_assert_false(orbital_source_download_sync(source, NULL, &download,
                                                &error));
    orbital_source_set_resolver_test_hook(NULL, NULL);
    g_assert_error(error, g_quark_from_static_string("orbital-source"), 2);
    g_assert_nonnull(strstr(error->message, "DNS resolution timeout"));
    g_assert_cmpuint(fixture.calls, ==, 1);
    g_assert_null(download);
    g_clear_error(&error);
    orbital_source_free(source);
}

#ifdef __linux__
typedef struct
{
    gint notification_fd;
    GCancellable *cancellable;
} ResolverCancelState;

typedef struct
{
    GMainLoop *loop;
    GSubprocess *process;
    gboolean timed_out;
    gchar *stdout_text;
    gchar *stderr_text;
    GError *error;
} ResolverProbeWait;

static gpointer
resolver_cancel_when_started(gpointer user_data)
{
    ResolverCancelState *state = user_data;
    gchar byte;

    while (read(state->notification_fd, &byte, 1) < 0 && errno == EINTR)
        ;
    g_cancellable_cancel(state->cancellable);
    return NULL;
}

static void
resolver_probe_communicated(GObject *object, GAsyncResult *result,
                            gpointer user_data)
{
    ResolverProbeWait *wait = user_data;

    if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(object), result,
                                              &wait->stdout_text,
                                              &wait->stderr_text,
                                              &wait->error))
    {
        if (wait->error == NULL)
            g_set_error_literal(&wait->error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                "DNS probe did not produce process output");
    }
    g_main_loop_quit(wait->loop);
}

static gboolean
resolver_probe_timeout(gpointer user_data)
{
    ResolverProbeWait *wait = user_data;

    wait->timed_out = TRUE;
    g_subprocess_force_exit(wait->process);
    return G_SOURCE_REMOVE;
}

static gint
resolver_probe_child(const gchar *mode)
{
    OrbitalSource *source = g_new0(OrbitalSource, 1);
    OrbitalDownloadResult *download = NULL;
    GCancellable *cancellable = NULL;
    ResolverCancelState cancel_state = {0};
    GThread *cancel_thread = NULL;
    GError *error = NULL;
    gint pipe_fds[2] = {-1, -1};
    gboolean cancelled = g_strcmp0(mode, "cancel") == 0;
    gboolean proxy_probe = g_strcmp0(mode, "proxy-timeout") == 0;
    gboolean result;

    curl_global_init(CURL_GLOBAL_DEFAULT);

    source->id = g_strdup("real-dns-probe");
    source->name = g_strdup("Real resolver probe");
    source->url = g_strdup(proxy_probe ?
        "http://127.0.0.1:9/orbital-data" :
        "http://gpredict-stalled-dns.test/orbital-data");
    source->format = g_strdup("json");
    if (cancelled)
    {
        if (pipe(pipe_fds) != 0)
            return 2;
        cancellable = g_cancellable_new();
        cancel_state.notification_fd = pipe_fds[0];
        cancel_state.cancellable = cancellable;
        {
            gchar *fd_text = g_strdup_printf("%d", pipe_fds[1]);
            g_setenv("GPREDICT_DNS_TEST_NOTIFY_FD", fd_text, TRUE);
            g_free(fd_text);
        }
        cancel_thread = g_thread_new("dns-cancel-barrier",
                                     resolver_cancel_when_started,
                                     &cancel_state);
    }

    result = orbital_source_download_sync(source, cancellable, &download,
                                          &error);
    if (cancel_thread != NULL)
    {
        g_thread_join(cancel_thread);
        close(pipe_fds[0]);
        close(pipe_fds[1]);
    }
    if (result)
    {
        orbital_download_result_free(download);
        g_clear_object(&cancellable);
        orbital_source_free(source);
        return 3;
    }

    g_print("%s\n", error != NULL ? error->message : "no downloader error");
    if (cancelled)
        result = error != NULL && strstr(error->message, "Download cancelled") != NULL;
    else
        result = error != NULL &&
            strstr(error->message, "DNS resolution timeout") != NULL;
    g_clear_error(&error);
    g_clear_object(&cancellable);
    orbital_source_free(source);
    return result ? 0 : 4;
}

static void
run_real_dns_probe(const gchar *mode, guint delay_ms,
                   gchar **stdout_text, gchar **marker_text,
                   gdouble *elapsed_seconds)
{
    gchar *executable = g_file_read_link("/proc/self/exe", NULL);
    gchar *directory = g_path_get_dirname(executable);
    gchar *shim = g_build_filename(directory, "test-dns-resolver-shim.so",
                                   NULL);
    gchar *marker_dir = g_dir_make_tmp("gpredict-real-dns-XXXXXX", NULL);
    gchar *marker = g_build_filename(marker_dir, "resolver-calls", NULL);
    gchar *delay = g_strdup_printf("%u", delay_ms);
    const gchar *argv[] = {executable, "--resolver-probe", mode, NULL};
    GSubprocessLauncher *launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
    GSubprocess *process;
    ResolverProbeWait wait = {0};
    gint64 started;
    guint timeout_id;

    g_assert_true(g_file_test(shim, G_FILE_TEST_IS_REGULAR));
    g_subprocess_launcher_setenv(launcher, "LD_PRELOAD", shim, TRUE);
    g_subprocess_launcher_setenv(launcher, "GPREDICT_DNS_TEST_HOST",
                                 "gpredict-stalled-dns.test", TRUE);
    g_subprocess_launcher_setenv(launcher, "GPREDICT_DNS_TEST_DELAY_MS",
                                 delay, TRUE);
    g_subprocess_launcher_setenv(launcher, "GPREDICT_DNS_TEST_MARKER",
                                 marker, TRUE);
    g_subprocess_launcher_setenv(launcher, "http_proxy", "", TRUE);
    g_subprocess_launcher_setenv(launcher, "https_proxy", "", TRUE);
    g_subprocess_launcher_setenv(launcher, "all_proxy", "", TRUE);
    g_subprocess_launcher_setenv(launcher, "ALL_PROXY", "", TRUE);
    g_subprocess_launcher_setenv(launcher, "NO_PROXY", "*", TRUE);
    g_subprocess_launcher_setenv(launcher, "no_proxy", "*", TRUE);
    if (g_strcmp0(mode, "proxy-timeout") == 0)
    {
        g_subprocess_launcher_setenv(
            launcher, "http_proxy",
            "http://gpredict-stalled-dns.test:8888", TRUE);
        g_subprocess_launcher_setenv(launcher, "NO_PROXY", "", TRUE);
        g_subprocess_launcher_setenv(launcher, "no_proxy", "", TRUE);
    }
    process = g_subprocess_launcher_spawnv(launcher, argv, &wait.error);
    g_assert_no_error(wait.error);
    g_object_unref(launcher);

    wait.process = process;
    wait.loop = g_main_loop_new(NULL, FALSE);
    started = g_get_monotonic_time();
    g_subprocess_communicate_utf8_async(process, NULL, NULL,
                                        resolver_probe_communicated, &wait);
    timeout_id = g_timeout_add_seconds(12, resolver_probe_timeout, &wait);
    g_main_loop_run(wait.loop);
    if (!wait.timed_out)
        g_source_remove(timeout_id);
    *elapsed_seconds = (gdouble) (g_get_monotonic_time() - started) /
        G_USEC_PER_SEC;

    g_assert_false(wait.timed_out);
    g_assert_no_error(wait.error);
    g_assert_true(g_subprocess_get_successful(process));
    *stdout_text = g_strdup(wait.stdout_text);
    g_assert_true(g_file_get_contents(marker, marker_text, NULL, NULL));

    g_clear_error(&wait.error);
    g_free(wait.stdout_text);
    g_free(wait.stderr_text);
    g_main_loop_unref(wait.loop);
    g_object_unref(process);
    g_remove(marker);
    g_rmdir(marker_dir);
    g_free(marker);
    g_free(marker_dir);
    g_free(delay);
    g_free(shim);
    g_free(directory);
    g_free(executable);
}

static void
test_libcurl_stalled_dns_deadline_and_cancellation(void)
{
    const curl_version_info_data *curl_info;
    gchar *timeout_output = NULL;
    gchar *timeout_markers = NULL;
    gchar *cancel_output = NULL;
    gchar *cancel_markers = NULL;
    gdouble timeout_elapsed = 0.0;
    gdouble cancel_elapsed = 0.0;
    guint timeout_calls;
    guint cancel_calls;

    g_assert_cmpint(curl_global_init(CURL_GLOBAL_DEFAULT), ==, CURLE_OK);
    curl_info = curl_version_info(CURLVERSION_NOW);

    if ((curl_info->features & CURL_VERSION_ASYNCHDNS) == 0 ||
        curl_info->ares != NULL)
    {
        g_test_skip("LD_PRELOAD resolver fixture requires libcurl's threaded resolver");
        return;
    }

    g_test_message("libcurl %s uses the threaded AsynchDNS resolver",
                   curl_info->version);
    run_real_dns_probe("timeout", 8000, &timeout_output,
                       &timeout_markers, &timeout_elapsed);
    g_assert_nonnull(strstr(timeout_output, "DNS resolution timeout"));
    {
        gchar **lines = g_strsplit(timeout_markers, "\n", -1);
        timeout_calls = g_strv_length(lines) - 1;
        g_strfreev(lines);
    }
    g_assert_cmpuint(timeout_calls, ==, 1);
    g_assert_cmpfloat(timeout_elapsed, <, 2.0);
    g_test_message("stalled DNS timed out in %.3fs after %u resolver call(s)",
                   timeout_elapsed, timeout_calls);

    {
        gchar *proxy_output = NULL;
        gchar *proxy_markers = NULL;
        gdouble proxy_elapsed = 0.0;
        guint proxy_calls;

        run_real_dns_probe("proxy-timeout", 8000, &proxy_output,
                           &proxy_markers, &proxy_elapsed);
        g_assert_nonnull(strstr(proxy_output, "DNS resolution timeout"));
        {
            gchar **lines = g_strsplit(proxy_markers, "\n", -1);
            proxy_calls = g_strv_length(lines) - 1;
            g_strfreev(lines);
        }
        g_assert_cmpuint(proxy_calls, ==, 1);
        g_assert_cmpfloat(proxy_elapsed, <, 2.0);
        g_test_message("stalled proxy DNS timed out in %.3fs", proxy_elapsed);
        g_free(proxy_output);
        g_free(proxy_markers);
    }

    run_real_dns_probe("cancel", 8000, &cancel_output,
                       &cancel_markers, &cancel_elapsed);
    g_assert_nonnull(strstr(cancel_output, "Download cancelled"));
    {
        gchar **lines = g_strsplit(cancel_markers, "\n", -1);
        cancel_calls = g_strv_length(lines) - 1;
        g_strfreev(lines);
    }
    g_assert_cmpuint(cancel_calls, ==, 1);
    g_assert_cmpfloat(cancel_elapsed, <, 2.0);
    g_test_message("DNS cancellation returned in %.3fs", cancel_elapsed);

    g_free(timeout_output);
    g_free(timeout_markers);
    g_free(cancel_output);
    g_free(cancel_markers);
}
#endif

typedef struct
{
    GSubprocess *process;
    gchar *directory;
    gchar *port_file;
    gchar *hits_file;
} TestProvider;

typedef struct
{
    GMainLoop *loop;
    OrbitalUpdateSummary summary;
    guint issue_count;
} UpdateAllTestState;

static guint update_all_refresh_count;

static TestProvider *
test_provider_start(const gchar *body, const gchar *delay_seconds)
{
    TestProvider *provider = g_new0(TestProvider, 1);
    gchar *server = NULL;
    gchar *body_file = NULL;
    gchar *script = NULL;
    gchar *argv[7];
    GError *error = NULL;
    guint attempt;

    provider->directory = g_dir_make_tmp("gpredict-provider-XXXXXX", &error);
    g_assert_no_error(error);
    server = g_build_filename(provider->directory, "server.py", NULL);
    body_file = g_build_filename(provider->directory, "response", NULL);
    provider->port_file = g_build_filename(provider->directory, "port", NULL);
    provider->hits_file = g_build_filename(provider->directory, "hits", NULL);
    script =
        "import http.server, sys\n"
        "body=open(sys.argv[1],'rb').read()\n"
        "delay=float(sys.argv[4])\n"
        "class H(http.server.BaseHTTPRequestHandler):\n"
        " def do_GET(self):\n"
        "  import time; time.sleep(delay)\n"
        "  with open(sys.argv[3],'a') as f: f.write(self.path+'\\n')\n"
        "  self.send_response(200)\n"
        "  self.send_header('Content-Type','application/octet-stream')\n"
        "  self.send_header('Content-Length',str(len(body)))\n"
        "  self.end_headers(); self.wfile.write(body)\n"
        " def log_message(self,*a): pass\n"
        "s=http.server.ThreadingHTTPServer(('127.0.0.1',0),H)\n"
        "open(sys.argv[2],'w').write(str(s.server_address[1]))\n"
        "s.serve_forever()\n";
    g_assert_true(g_file_set_contents(server, script, -1, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(body_file, body, -1, &error));
    g_assert_no_error(error);

    argv[0] = (gchar *) "python3";
    argv[1] = server;
    argv[2] = body_file;
    argv[3] = provider->port_file;
    argv[4] = provider->hits_file;
    argv[5] = (gchar *) delay_seconds;
    argv[6] = NULL;
    provider->process = g_subprocess_newv((const gchar *const *) argv,
                                          G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);
    for (attempt = 0; attempt < 100; attempt++)
    {
        g_usleep(10000);
        if (g_file_test(provider->port_file, G_FILE_TEST_EXISTS))
            break;
    }
    g_assert_true(g_file_test(provider->port_file, G_FILE_TEST_EXISTS));
    g_free(server);
    g_free(body_file);
    return provider;
}

static gchar *
test_provider_url(TestProvider *provider, const gchar *path)
{
    gchar *port = NULL;
    gchar *url;
    g_assert_true(g_file_get_contents(provider->port_file, &port, NULL, NULL));
    url = g_strdup_printf("http://127.0.0.1:%s/%s", g_strstrip(port), path);
    g_free(port);
    return url;
}

static void
test_provider_stop(TestProvider *provider)
{
    gchar *server = g_build_filename(provider->directory, "server.py", NULL);
    gchar *body = g_build_filename(provider->directory, "response", NULL);
    g_subprocess_force_exit(provider->process);
    g_subprocess_wait(provider->process, NULL, NULL);
    g_object_unref(provider->process);
    g_remove(server);
    g_remove(body);
    g_remove(provider->port_file);
    g_remove(provider->hits_file);
    g_rmdir(provider->directory);
    g_free(server);
    g_free(body);
    g_free(provider->directory);
    g_free(provider->port_file);
    g_free(provider->hits_file);
    g_free(provider);
}

typedef struct
{
    GSubprocess *process;
    gchar *directory;
    gchar *port_file;
    gchar *started_file;
    gchar *release_file;
    gchar *hits_file;
} BarrierProvider;

typedef struct
{
    GMainLoop *loop;
    GMutex lock;
    OrbitalUpdateSummary summary;
    guint rejected;
    guint completed;
} ConcurrentUpdateState;

static GSourceFunc fake_scheduled_callback;
static guint fake_scheduled_interval;
static guint fake_timer_add_count;
static guint fake_timer_remove_count;
static guint fake_timer_add(guint seconds, GSourceFunc callback,
                            gpointer data);
static gboolean fake_timer_remove(guint timer_id);

static BarrierProvider *
barrier_provider_start(const gchar *body)
{
    const gchar *script =
        "import http.server,os,sys,time\n"
        "body=open(sys.argv[1],'rb').read()\n"
        "class H(http.server.BaseHTTPRequestHandler):\n"
        " def do_GET(self):\n"
        "  open(sys.argv[3],'w').write('started')\n"
        "  with open(sys.argv[5],'a') as f: f.write(self.path+'\\n')\n"
        "  while not os.path.exists(sys.argv[4]): time.sleep(.005)\n"
        "  self.send_response(200); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body)\n"
        " def log_message(self,*a): pass\n"
        "s=http.server.ThreadingHTTPServer(('127.0.0.1',0),H)\n"
        "open(sys.argv[2],'w').write(str(s.server_address[1])); s.serve_forever()\n";
    BarrierProvider *provider = g_new0(BarrierProvider, 1);
    gchar *server = NULL;
    gchar *body_file = NULL;
    gchar *argv[8];
    GError *error = NULL;
    guint attempt;

    provider->directory = g_dir_make_tmp("gpredict-barrier-provider-XXXXXX",
                                         &error);
    g_assert_no_error(error);
    server = g_build_filename(provider->directory, "server.py", NULL);
    body_file = g_build_filename(provider->directory, "response.json", NULL);
    provider->port_file = g_build_filename(provider->directory, "port", NULL);
    provider->started_file = g_build_filename(provider->directory, "started",
                                               NULL);
    provider->release_file = g_build_filename(provider->directory, "release",
                                               NULL);
    provider->hits_file = g_build_filename(provider->directory, "hits", NULL);
    g_assert_true(g_file_set_contents(server, script, -1, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(body_file, body, -1, &error));
    g_assert_no_error(error);
    argv[0] = (gchar *) "python3";
    argv[1] = server;
    argv[2] = body_file;
    argv[3] = provider->port_file;
    argv[4] = provider->started_file;
    argv[5] = provider->release_file;
    argv[6] = provider->hits_file;
    argv[7] = NULL;
    provider->process = g_subprocess_newv((const gchar *const *) argv,
                                          G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);
    for (attempt = 0; attempt < 100; attempt++)
    {
        g_usleep(10000);
        if (g_file_test(provider->port_file, G_FILE_TEST_EXISTS))
            break;
    }
    g_assert_true(g_file_test(provider->port_file, G_FILE_TEST_EXISTS));
    g_free(server);
    g_free(body_file);
    return provider;
}

static gchar *
barrier_provider_url(BarrierProvider *provider)
{
    gchar *port = NULL;
    gchar *url;

    g_assert_true(g_file_get_contents(provider->port_file, &port, NULL, NULL));
    url = g_strdup_printf("http://127.0.0.1:%s/blocked", g_strstrip(port));
    g_free(port);
    return url;
}

static void
barrier_provider_reset(BarrierProvider *provider)
{
    g_remove(provider->started_file);
    g_remove(provider->release_file);
    g_remove(provider->hits_file);
}

static void
barrier_provider_release(BarrierProvider *provider)
{
    GError *error = NULL;
    g_assert_true(g_file_set_contents(provider->release_file, "go", -1,
                                      &error));
    g_assert_no_error(error);
}

static void
barrier_provider_stop(BarrierProvider *provider)
{
    gchar *server = g_build_filename(provider->directory, "server.py", NULL);
    gchar *body = g_build_filename(provider->directory, "response.json", NULL);

    g_subprocess_force_exit(provider->process);
    g_subprocess_wait(provider->process, NULL, NULL);
    g_object_unref(provider->process);
    g_remove(server);
    g_remove(body);
    g_remove(provider->port_file);
    g_remove(provider->started_file);
    g_remove(provider->release_file);
    g_remove(provider->hits_file);
    g_rmdir(provider->directory);
    g_free(server);
    g_free(body);
    g_free(provider->directory);
    g_free(provider->port_file);
    g_free(provider->started_file);
    g_free(provider->release_file);
    g_free(provider->hits_file);
    g_free(provider);
}

static void
concurrent_update_done(OrbitalUpdateSummary *summary, GPtrArray *issues,
                       gpointer user_data)
{
    ConcurrentUpdateState *state = user_data;
    gboolean finished = FALSE;

    g_mutex_lock(&state->lock);
    if (summary->sources_attempted == 0 && summary->sources_failed == 1)
        state->rejected++;
    else
    {
        state->summary = *summary;
        state->completed++;
        finished = TRUE;
    }
    g_mutex_unlock(&state->lock);
    if (finished && state->loop != NULL)
        g_main_loop_quit(state->loop);
    (void)issues;
}

static void
concurrent_state_init(ConcurrentUpdateState *state)
{
    memset(state, 0, sizeof(*state));
    g_mutex_init(&state->lock);
    state->loop = g_main_loop_new(NULL, FALSE);
}

static void
concurrent_state_clear(ConcurrentUpdateState *state)
{
    g_main_loop_unref(state->loop);
    g_mutex_clear(&state->lock);
}

static void
wait_for_barrier_request(BarrierProvider *provider)
{
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

    while ((!g_file_test(provider->started_file, G_FILE_TEST_EXISTS) ||
            !g_file_test(provider->hits_file, G_FILE_TEST_EXISTS)) &&
           g_get_monotonic_time() < deadline)
    {
        while (g_main_context_iteration(NULL, FALSE))
            ;
        g_usleep(1000);
    }
    g_assert_true(g_file_test(provider->started_file, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(provider->hits_file, G_FILE_TEST_EXISTS));
}

static void
wait_for_update(ConcurrentUpdateState *state)
{
    g_mutex_lock(&state->lock);
    if (state->completed == 0)
    {
        g_mutex_unlock(&state->lock);
        g_main_loop_run(state->loop);
    }
    else
        g_mutex_unlock(&state->lock);
}

static void
wait_for_scheduler_idle(void)
{
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

    while (orbital_source_scheduler_is_running() &&
           g_get_monotonic_time() < deadline)
    {
        while (g_main_context_iteration(NULL, FALSE))
            ;
        g_usleep(1000);
    }
    g_assert_false(orbital_source_scheduler_is_running());
}

typedef struct
{
    GMutex mutex;
    GCond cond;
    guint ready;
    gboolean release;
    ConcurrentUpdateState *state;
} SimultaneousSubmit;

static gpointer
simultaneous_submit_update(gpointer user_data)
{
    SimultaneousSubmit *submit = user_data;

    g_mutex_lock(&submit->mutex);
    submit->ready++;
    g_cond_broadcast(&submit->cond);
    while (!submit->release)
        g_cond_wait(&submit->cond, &submit->mutex);
    g_mutex_unlock(&submit->mutex);
    orbital_source_scheduler_update_now_async(NULL, NULL,
                                              concurrent_update_done,
                                              submit->state);
    return NULL;
}

static void
test_scheduler_concurrent_operation_exclusion(void)
{
    const gchar *first_json =
        "[{\"OBJECT_NAME\":\"Barrier satellite\",\"NORAD_CAT_ID\":88897,"
        "\"EPOCH\":\"2025-01-02T03:04:05Z\",\"MEAN_MOTION\":15.5,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":120,\"ARG_OF_PERICENTER\":240,"
        "\"MEAN_ANOMALY\":10}]";
    const gchar *second_json =
        "[{\"OBJECT_NAME\":\"Queued satellite\",\"NORAD_CAT_ID\":88898,"
        "\"EPOCH\":\"2025-01-02T03:04:05Z\",\"MEAN_MOTION\":15.5,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":120,\"ARG_OF_PERICENTER\":240,"
        "\"MEAN_ANOMALY\":10}]";
    BarrierProvider *barrier = barrier_provider_start(first_json);
    TestProvider *second_provider = test_provider_start(second_json, "0");
    gchar *satdata = get_satdata_dir();
    gchar *config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    gchar *barrier_satellite = g_build_filename(satdata, "88897.sat", NULL);
    gchar *queued_satellite = g_build_filename(satdata, "88898.sat", NULL);
    GPtrArray *sources;
    OrbitalSource *first_source = g_new0(OrbitalSource, 1);
    OrbitalSource *second_source = g_new0(OrbitalSource, 1);
    GError *error = NULL;
    ConcurrentUpdateState state;
    GCancellable *cancellable;
    gchar *hits = NULL;
    gchar *second_hits = NULL;
    guint i;
    gint previous_rejections;

    g_mkdir_with_parents(satdata, 0700);
    g_remove(config);
    g_remove(barrier_satellite);
    g_remove(queued_satellite);
    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;
    first_source->id = g_strdup("barrier-source");
    first_source->name = g_strdup("Barrier source");
    first_source->url = barrier_provider_url(barrier);
    first_source->format = g_strdup("json");
    first_source->priority = 1;
    first_source->enabled = TRUE;
    second_source->id = g_strdup("queued-source");
    second_source->name = g_strdup("Queued source");
    second_source->url = test_provider_url(second_provider, "queued");
    second_source->format = g_strdup("json");
    second_source->priority = 2;
    second_source->enabled = TRUE;
    g_ptr_array_add(sources, first_source);
    g_ptr_array_add(sources, second_source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);
    g_assert_true(orbital_sources_save_auto_interval(300, TRUE, &error));
    g_assert_no_error(error);
    fake_scheduled_callback = NULL;
    fake_timer_add_count = 0;
    fake_timer_remove_count = 0;
    orbital_source_scheduler_set_timer_functions(fake_timer_add,
                                                 fake_timer_remove);
    orbital_source_scheduler_start();
    g_assert_cmpuint(fake_timer_add_count, ==, 1);
    g_assert_nonnull(fake_scheduled_callback);

    concurrent_state_init(&state);
    barrier_provider_reset(barrier);
    fake_scheduled_callback(NULL);
    wait_for_barrier_request(barrier);
    g_assert_true(orbital_source_scheduler_is_running());
    previous_rejections = state.rejected;
    orbital_source_scheduler_update_now_async(NULL, NULL,
                                              concurrent_update_done, &state);
    orbital_source_scheduler_update_source_async(
        "queued-source", NULL, NULL, concurrent_update_done, &state);
    g_assert_cmpuint(state.rejected - previous_rejections, ==, 2);
    g_assert_true(orbital_source_scheduler_is_running());
    barrier_provider_release(barrier);
    wait_for_scheduler_idle();
    g_assert_true(g_file_test(barrier_satellite, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(queued_satellite, G_FILE_TEST_IS_REGULAR));
    concurrent_state_clear(&state);

    concurrent_state_init(&state);
    barrier_provider_reset(barrier);
    orbital_source_scheduler_update_now_async(NULL, NULL,
                                              concurrent_update_done, &state);
    wait_for_barrier_request(barrier);
    previous_rejections = state.rejected;
    fake_scheduled_callback(NULL);
    orbital_source_scheduler_update_source_async(
        "queued-source", NULL, NULL, concurrent_update_done, &state);
    g_assert_cmpuint(state.rejected - previous_rejections, ==, 1);
    barrier_provider_release(barrier);
    wait_for_update(&state);
    g_assert_cmpuint(state.summary.sources_successful, ==, 2);
    concurrent_state_clear(&state);

    concurrent_state_init(&state);
    barrier_provider_reset(barrier);
    orbital_source_scheduler_update_source_async(
        "barrier-source", NULL, NULL, concurrent_update_done, &state);
    wait_for_barrier_request(barrier);
    orbital_source_scheduler_update_now_async(NULL, NULL,
                                              concurrent_update_done, &state);
    g_assert_cmpuint(state.rejected, ==, 1);
    barrier_provider_release(barrier);
    wait_for_update(&state);
    g_assert_cmpuint(state.summary.sources_attempted, ==, 1);
    concurrent_state_clear(&state);

    concurrent_state_init(&state);
    barrier_provider_reset(barrier);
    cancellable = g_cancellable_new();
    g_remove(second_provider->hits_file);
    orbital_source_scheduler_update_now_async(cancellable, NULL,
                                              concurrent_update_done, &state);
    wait_for_barrier_request(barrier);
    orbital_source_scheduler_stop();
    barrier_provider_release(barrier);
    wait_for_update(&state);
    g_assert_true(state.summary.cancelled);
    g_assert_false(g_file_test(second_provider->hits_file,
                               G_FILE_TEST_EXISTS));
    concurrent_state_clear(&state);
    g_object_unref(cancellable);
    orbital_source_scheduler_set_timer_functions(NULL, NULL);

    barrier_provider_reset(barrier);
    concurrent_state_init(&state);
    {
        SimultaneousSubmit submit = {0};
        GThread *first_thread;
        GThread *second_thread;

        submit.state = &state;
        g_mutex_init(&submit.mutex);
        g_cond_init(&submit.cond);
        first_thread = g_thread_new("update-submit-a",
                                    simultaneous_submit_update, &submit);
        second_thread = g_thread_new("update-submit-b",
                                     simultaneous_submit_update, &submit);
        g_mutex_lock(&submit.mutex);
        while (submit.ready < 2)
            g_cond_wait(&submit.cond, &submit.mutex);
        submit.release = TRUE;
        g_cond_broadcast(&submit.cond);
        g_mutex_unlock(&submit.mutex);
        wait_for_barrier_request(barrier);
        g_thread_join(first_thread);
        g_thread_join(second_thread);
        g_assert_cmpuint(state.rejected, ==, 1);
        g_assert_true(g_file_get_contents(barrier->hits_file, &hits, NULL,
                                          &error));
        g_assert_no_error(error);
        g_assert_cmpstr(hits, ==, "/blocked\n");
        barrier_provider_release(barrier);
        wait_for_update(&state);
        g_assert_cmpuint(state.completed, ==, 1);
        g_assert_cmpuint(state.summary.sources_attempted, ==, 2);
        g_cond_clear(&submit.cond);
        g_mutex_clear(&submit.mutex);
    }
    concurrent_state_clear(&state);

    g_assert_true(g_file_get_contents(second_provider->hits_file, &second_hits,
                                      NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(second_hits, "/queued"));
    orbital_source_scheduler_stop();
    barrier_provider_stop(barrier);
    test_provider_stop(second_provider);
    g_remove(barrier_satellite);
    g_remove(queued_satellite);
    g_remove(config);
    g_free(hits);
    g_free(second_hits);
    g_free(barrier_satellite);
    g_free(queued_satellite);
    g_free(config);
    g_free(satdata);
}

typedef enum
{
    SHUTDOWN_DURING_DOWNLOAD,
    SHUTDOWN_DURING_PARSE,
    SHUTDOWN_DURING_PERSIST,
    SHUTDOWN_AFTER_PERSIST,
    SHUTDOWN_AUTOMATIC_UPDATE,
    SHUTDOWN_INDIVIDUAL_UPDATE,
    SHUTDOWN_CALLBACK_PENDING
} ShutdownTestMode;

typedef struct
{
    GMainLoop *loop;
    GMutex mutex;
    GCond cond;
    OmmImportTestPhase phase;
    gboolean phase_entered;
    gboolean release_phase;
    gboolean expect_done;
    guint done_count;
    guint shutdown_count;
    guint repeated_shutdown_count;
    guint rejected_count;
    guint progress_count;
    guint progress_at_shutdown;
    guint refresh_count;
    OrbitalUpdateSummary summary;
} ShutdownTestState;

static ShutdownTestState *active_shutdown_test;

static void
shutdown_test_refresh(void)
{
    if (active_shutdown_test != NULL)
        active_shutdown_test->refresh_count++;
}

static void
shutdown_test_done(OrbitalUpdateSummary *summary, GPtrArray *issues,
                   gpointer user_data)
{
    ShutdownTestState *state = user_data;

    state->summary = *summary;
    state->done_count++;
    if (state->shutdown_count > 0)
        g_main_loop_quit(state->loop);
    (void)issues;
}

static void
shutdown_test_progress(const gchar *source_name, const gchar *status,
                       guint completed, guint total, gpointer user_data)
{
    ShutdownTestState *state = user_data;

    state->progress_count++;
    (void)source_name;
    (void)status;
    (void)completed;
    (void)total;
}

static void
shutdown_test_completed(gpointer user_data)
{
    ShutdownTestState *state = user_data;

    state->shutdown_count++;
    if (!state->expect_done || state->done_count > 0)
        g_main_loop_quit(state->loop);
}

static void
shutdown_test_repeated_completed(gpointer user_data)
{
    ShutdownTestState *state = user_data;

    state->repeated_shutdown_count++;
}

static void
shutdown_test_rejected(OrbitalUpdateSummary *summary, GPtrArray *issues,
                       gpointer user_data)
{
    ShutdownTestState *state = user_data;

    g_assert_cmpuint(summary->sources_failed, ==, 1);
    g_assert_cmpuint(issues->len, ==, 1);
    g_assert_nonnull(strstr(g_ptr_array_index(issues, 0),
                            "application is shutting down"));
    state->rejected_count++;
}

static void
shutdown_import_test_hook(OmmImportTestPhase phase, gpointer user_data)
{
    ShutdownTestState *state = user_data;

    if (phase != state->phase)
        return;
    g_mutex_lock(&state->mutex);
    state->phase_entered = TRUE;
    g_cond_broadcast(&state->cond);
    while (!state->release_phase)
        g_cond_wait(&state->cond, &state->mutex);
    g_mutex_unlock(&state->mutex);
}

static void
shutdown_test_wait_for_phase(ShutdownTestState *state)
{
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

    g_mutex_lock(&state->mutex);
    while (!state->phase_entered &&
           g_cond_wait_until(&state->cond, &state->mutex, deadline))
        ;
    g_assert_true(state->phase_entered);
    g_mutex_unlock(&state->mutex);
}

static void
shutdown_test_release_phase(ShutdownTestState *state)
{
    g_mutex_lock(&state->mutex);
    state->release_phase = TRUE;
    g_cond_broadcast(&state->cond);
    g_mutex_unlock(&state->mutex);
}

static void
shutdown_test_assert_satellite(const gchar *path, gdouble mean_motion)
{
    GKeyFile *satellite = g_key_file_new();
    GError *error = NULL;

    g_assert_true(g_key_file_load_from_file(satellite, path,
                                            G_KEY_FILE_NONE, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(g_key_file_get_double(satellite, "OrbitalElements",
                                            "MEAN_MOTION", &error), ==,
                      mean_motion);
    g_assert_no_error(error);
    g_key_file_unref(satellite);
}

static void
shutdown_test_run(ShutdownTestMode mode)
{
    const gchar *initial =
        "[{\"OBJECT_NAME\":\"Shutdown satellite\",\"NORAD_CAT_ID\":88890,"
        "\"EPOCH\":\"2024-01-01T00:00:00Z\",\"MEAN_MOTION\":13.8,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":100,\"ARG_OF_PERICENTER\":200,"
        "\"MEAN_ANOMALY\":10}]";
    const gchar *updated =
        "[{\"OBJECT_NAME\":\"Shutdown satellite\",\"NORAD_CAT_ID\":88890,"
        "\"EPOCH\":\"2025-02-01T00:00:00Z\",\"MEAN_MOTION\":15.7,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":110,\"ARG_OF_PERICENTER\":210,"
        "\"MEAN_ANOMALY\":20}]";
    BarrierProvider *provider = barrier_provider_start(updated);
    ShutdownTestState state = {0};
    gchar *satdata = get_satdata_dir();
    gchar *satellite_path = g_build_filename(satdata, "88890.sat", NULL);
    gchar *config_path = g_build_filename(satdata, "orbital-sources.conf",
                                          NULL);
    GPtrArray *sources;
    OrbitalSource *source = g_new0(OrbitalSource, 1);
    OmmImportSummary import_summary;
    GPtrArray *issues = NULL;
    GError *error = NULL;
    guint i;

    g_mkdir_with_parents(satdata, 0700);
    g_remove(satellite_path);
    g_remove(config_path);
    g_assert_true(omm_import_orbital_data(initial, -1, OMM_FORMAT_JSON,
                                          satdata, "shutdown-seed", 1,
                                          &import_summary, &issues, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(issues);

    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;
    source->id = g_strdup("shutdown-barrier");
    source->name = g_strdup("Shutdown barrier provider");
    source->url = barrier_provider_url(provider);
    source->format = g_strdup("json");
    source->priority = 1;
    source->enabled = TRUE;
    g_ptr_array_add(sources, source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);

    state.loop = g_main_loop_new(NULL, FALSE);
    state.expect_done = mode != SHUTDOWN_AUTOMATIC_UPDATE;
    g_mutex_init(&state.mutex);
    g_cond_init(&state.cond);
    active_shutdown_test = &state;
    orbital_source_scheduler_set_refresh_callback(shutdown_test_refresh);
    if (mode == SHUTDOWN_DURING_PARSE ||
        mode == SHUTDOWN_DURING_PERSIST ||
        mode == SHUTDOWN_AFTER_PERSIST)
    {
        state.phase = mode == SHUTDOWN_DURING_PARSE ?
            OMM_IMPORT_TEST_BEFORE_PARSE :
            mode == SHUTDOWN_AFTER_PERSIST ? OMM_IMPORT_TEST_AFTER_PERSIST :
            OMM_IMPORT_TEST_BEFORE_PERSIST;
        omm_import_set_test_hook(shutdown_import_test_hook, &state);
    }

    fake_scheduled_callback = NULL;
    fake_timer_add_count = 0;
    fake_timer_remove_count = 0;
    orbital_source_scheduler_set_timer_functions(fake_timer_add,
                                                 fake_timer_remove);
    g_assert_true(orbital_sources_save_auto_interval(300, TRUE, &error));
    g_assert_no_error(error);
    orbital_source_scheduler_start();
    g_assert_nonnull(fake_scheduled_callback);

    if (mode == SHUTDOWN_AUTOMATIC_UPDATE)
    {
        fake_scheduled_callback(NULL);
    }
    else if (mode == SHUTDOWN_INDIVIDUAL_UPDATE)
        orbital_source_scheduler_update_source_async(
            "shutdown-barrier", NULL, shutdown_test_progress,
            shutdown_test_done, &state);
    else
        orbital_source_scheduler_update_now_async(
            NULL,
            mode == SHUTDOWN_CALLBACK_PENDING ? NULL :
            shutdown_test_progress,
            shutdown_test_done, &state);

    if (mode == SHUTDOWN_DURING_PARSE ||
        mode == SHUTDOWN_DURING_PERSIST ||
        mode == SHUTDOWN_AFTER_PERSIST)
    {
        wait_for_barrier_request(provider);
        barrier_provider_release(provider);
        shutdown_test_wait_for_phase(&state);
    }
    else
        wait_for_barrier_request(provider);

    if (mode == SHUTDOWN_CALLBACK_PENDING)
    {
        while (g_main_context_iteration(NULL, FALSE))
            ;
        barrier_provider_release(provider);
        {
            gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
            while (!g_main_context_pending(NULL) &&
                   g_get_monotonic_time() < deadline)
                g_thread_yield();
            g_assert_true(g_main_context_pending(NULL));
        }
    }

    orbital_source_scheduler_shutdown(shutdown_test_completed, &state);
    state.progress_at_shutdown = state.progress_count;
    orbital_source_scheduler_shutdown(shutdown_test_repeated_completed,
                                      &state);
    orbital_source_scheduler_update_now_async(
        NULL, NULL, shutdown_test_rejected, &state);
    orbital_source_scheduler_update_source_async(
        "shutdown-barrier", NULL, NULL, shutdown_test_rejected, &state);
    g_assert_cmpuint(state.rejected_count, ==, 2);
    orbital_source_scheduler_start();
    g_assert_cmpuint(fake_timer_add_count, ==, 1);
    g_assert_cmpuint(fake_timer_remove_count, ==, 1);
    fake_scheduled_callback(NULL);
    if (mode == SHUTDOWN_DURING_PARSE ||
        mode == SHUTDOWN_DURING_PERSIST ||
        mode == SHUTDOWN_AFTER_PERSIST)
        shutdown_test_release_phase(&state);
    else if (mode != SHUTDOWN_CALLBACK_PENDING)
        barrier_provider_release(provider);

    while ((state.expect_done && state.done_count == 0) ||
           state.shutdown_count == 0)
        g_main_loop_run(state.loop);

    g_assert_cmpuint(state.done_count, ==, state.expect_done ? 1 : 0);
    g_assert_cmpuint(state.shutdown_count, ==, 1);
    g_assert_cmpuint(state.repeated_shutdown_count, ==, 0);
    g_assert_cmpuint(state.progress_count, ==, state.progress_at_shutdown);
    g_assert_cmpuint(state.refresh_count, ==, 0);
    g_assert_true(orbital_source_scheduler_is_shutting_down());
    if (mode == SHUTDOWN_CALLBACK_PENDING ||
        mode == SHUTDOWN_AFTER_PERSIST)
    {
        g_assert_cmpint(state.summary.cancelled, ==,
                        mode == SHUTDOWN_AFTER_PERSIST);
        shutdown_test_assert_satellite(satellite_path, 15.7);
    }
    else if (mode == SHUTDOWN_AUTOMATIC_UPDATE)
        shutdown_test_assert_satellite(satellite_path, 13.8);
    else
    {
        g_assert_true(state.summary.cancelled);
        shutdown_test_assert_satellite(satellite_path, 13.8);
    }
    orbital_source_scheduler_set_timer_functions(NULL, NULL);
    if (mode == SHUTDOWN_DURING_PARSE ||
        mode == SHUTDOWN_DURING_PERSIST ||
        mode == SHUTDOWN_AFTER_PERSIST)
        omm_import_set_test_hook(NULL, NULL);

    active_shutdown_test = NULL;
    g_main_loop_unref(state.loop);
    g_cond_clear(&state.cond);
    g_mutex_clear(&state.mutex);
    barrier_provider_stop(provider);
    g_remove(satellite_path);
    g_remove(config_path);
    g_free(satellite_path);
    g_free(config_path);
    g_free(satdata);
}

static void
test_shutdown_subprocess(ShutdownTestMode mode)
{
    if (!g_test_subprocess())
    {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC,
                               G_TEST_SUBPROCESS_DEFAULT);
        g_test_trap_assert_passed();
        return;
    }
    shutdown_test_run(mode);
}

static void test_shutdown_during_download(void)
{
    test_shutdown_subprocess(SHUTDOWN_DURING_DOWNLOAD);
}

static void test_shutdown_during_parse(void)
{
    test_shutdown_subprocess(SHUTDOWN_DURING_PARSE);
}

static void test_shutdown_during_persist(void)
{
    test_shutdown_subprocess(SHUTDOWN_DURING_PERSIST);
}

static void test_shutdown_after_persist(void)
{
    test_shutdown_subprocess(SHUTDOWN_AFTER_PERSIST);
}

static void test_shutdown_automatic_update(void)
{
    test_shutdown_subprocess(SHUTDOWN_AUTOMATIC_UPDATE);
}

static void test_shutdown_individual_update(void)
{
    test_shutdown_subprocess(SHUTDOWN_INDIVIDUAL_UPDATE);
}

static void test_shutdown_pending_completion(void)
{
    test_shutdown_subprocess(SHUTDOWN_CALLBACK_PENDING);
}

static void
update_all_refresh(void)
{
    update_all_refresh_count++;
}

static void
update_all_done(OrbitalUpdateSummary *summary, GPtrArray *issues,
               gpointer user_data)
{
    UpdateAllTestState *state = user_data;
    guint i;

    state->summary = *summary;
    state->issue_count = issues->len;
    for (i = 0; i < issues->len; i++)
        g_test_message("Update All issue: %s",
                       (const gchar *) g_ptr_array_index(issues, i));
    g_main_loop_quit(state->loop);
}

static void
test_two_provider_update_all_pipeline(void)
{
    const gchar *omm_json =
        "[{\"OBJECT_NAME\":\"ISS (ZARYA)\",\"OBJECT_ID\":\"1998-067A\","
        "\"CENTER_NAME\":\"EARTH\",\"REF_FRAME\":\"TEME\","
        "\"TIME_SYSTEM\":\"UTC\",\"MEAN_ELEMENT_THEORY\":\"SGP4\","
        "\"NORAD_CAT_ID\":88888,\"EPOCH\":\"2024-01-02T03:04:05Z\","
        "\"MEAN_MOTION\":15.5,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":51.6,\"RA_OF_ASC_NODE\":120,"
        "\"ARG_OF_PERICENTER\":240,\"MEAN_ANOMALY\":10,"
        "\"BSTAR\":0.0001},"
        "{\"OBJECT_NAME\":\"Nine Digit Test\",\"CENTER_NAME\":\"EARTH\","
        "\"REF_FRAME\":\"TEME\",\"TIME_SYSTEM\":\"UTC\","
        "\"MEAN_ELEMENT_THEORY\":\"SGP4\",\"NORAD_CAT_ID\":999999999,"
        "\"EPOCH\":\"2024-01-03T03:04:05Z\",\"MEAN_MOTION\":14.2,"
        "\"ECCENTRICITY\":0.002,\"INCLINATION\":30,"
        "\"RA_OF_ASC_NODE\":100,\"ARG_OF_PERICENTER\":200,"
        "\"MEAN_ANOMALY\":5}]";
    const gchar *tle_text =
        "Legacy ISS\n"
        "1 88888U          80275.98708465  .00073094  13844-3  66816-4 0     9\n"
        "2 88888  72.8435 115.9689 0086731  52.6988 110.5714 16.05824518   103\n";
    TestProvider *omm_provider = test_provider_start(omm_json, "0");
    TestProvider *tle_provider = test_provider_start(tle_text, "0");
    gchar *satdata = get_satdata_dir();
    gchar *shared_path = g_build_filename(satdata, "88888.sat", NULL);
    gchar *large_path = g_build_filename(satdata, "999999999.sat", NULL);
    gchar *config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    GPtrArray *sources;
    OrbitalSource *tle_source = g_new0(OrbitalSource, 1);
    OrbitalSource *omm_source = g_new0(OrbitalSource, 1);
    UpdateAllTestState state = {0};
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    GKeyFile *satellite;
    gchar *source_id;
    gchar *nickname;
    gdouble mean_motion;
    OmmElements *persisted_elements = NULL;
    sat_t persisted_satellite = {0};
    gchar *omm_hits = NULL;
    gchar *tle_hits = NULL;
    GError *error = NULL;
    GDir *directory;
    const gchar *entry;
    guint satellite_files = 0;
    guint i;

    g_mkdir_with_parents(satdata, 0700);
    g_remove(shared_path);
    g_remove(large_path);
    g_remove(config);
    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;
    tle_source->id = g_strdup("local-tle");
    tle_source->name = g_strdup("Local TLE provider");
    tle_source->url = test_provider_url(tle_provider, "tle");
    tle_source->format = g_strdup("tle");
    tle_source->priority = 1;
    tle_source->enabled = TRUE;
    omm_source->id = g_strdup("local-omm");
    omm_source->name = g_strdup("Local OMM provider");
    omm_source->url = test_provider_url(omm_provider, "omm");
    omm_source->format = g_strdup("json");
    omm_source->priority = 10;
    omm_source->enabled = TRUE;
    g_ptr_array_add(sources, tle_source);
    g_ptr_array_add(sources, omm_source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);

    update_all_refresh_count = 0;
    orbital_source_scheduler_set_refresh_callback(update_all_refresh);
    state.loop = loop;
    orbital_source_scheduler_update_now_async(NULL, NULL, update_all_done,
                                              &state);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);
    orbital_source_scheduler_set_refresh_callback(NULL);

    g_assert_cmpuint(state.summary.sources_attempted, ==, 2);
    g_assert_cmpuint(state.summary.sources_successful, ==, 2);
    g_assert_cmpuint(state.summary.sources_failed, ==, 0);
    g_assert_cmpuint(state.summary.records_downloaded, ==, 3);
    g_assert_cmpuint(state.summary.records_added, ==, 2);
    g_assert_cmpuint(state.summary.records_updated, ==, 1);
    g_assert_cmpuint(state.summary.records_unchanged, ==, 0);
    g_assert_cmpuint(state.issue_count, ==, 0);
    g_assert_cmpuint(update_all_refresh_count, ==, 1);
    g_assert_true(g_file_test(shared_path, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(large_path, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_get_contents(omm_provider->hits_file, &omm_hits,
                                      NULL, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_get_contents(tle_provider->hits_file, &tle_hits,
                                      NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(omm_hits, "/omm"));
    g_assert_nonnull(strstr(tle_hits, "/tle"));

    satellite = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(satellite, shared_path,
                                            G_KEY_FILE_NONE, &error));
    g_assert_no_error(error);
    source_id = g_key_file_get_string(satellite, "OrbitalElements",
                                      "SOURCE_ID", &error);
    g_assert_no_error(error);
    mean_motion = g_key_file_get_double(satellite, "OrbitalElements",
                                        "MEAN_MOTION", &error);
    g_assert_no_error(error);
    nickname = g_key_file_get_string(satellite, "Satellite", "NICKNAME",
                                     &error);
    g_assert_no_error(error);
    g_assert_cmpstr(source_id, ==, "local-omm");
    g_assert_cmpfloat(mean_motion, ==, 15.5);
    g_assert_cmpstr(nickname, ==, "Legacy ISS");
    g_assert_true(omm_elements_from_key_file(satellite, "OrbitalElements",
                                             &persisted_elements, &error));
    g_assert_no_error(error);
    g_key_file_unref(satellite);
    g_free(source_id);
    g_free(nickname);
    g_assert_true(omm_elements_to_tle(persisted_elements,
                                     &persisted_satellite.tle, &error));
    g_assert_no_error(error);
    select_ephemeris(&persisted_satellite);
    if (persisted_satellite.flags & DEEP_SPACE_EPHEM_FLAG)
        SDP4(&persisted_satellite, 0.0);
    else
        SGP4(&persisted_satellite, 0.0);
    g_assert_true(isfinite(persisted_satellite.pos.x));
    g_assert_true(isfinite(persisted_satellite.pos.y));
    g_assert_true(isfinite(persisted_satellite.pos.z));
    omm_elements_free(persisted_elements);

    directory = g_dir_open(satdata, 0, &error);
    g_assert_no_error(error);
    while ((entry = g_dir_read_name(directory)) != NULL)
        if (g_str_has_suffix(entry, ".sat"))
            satellite_files++;
    g_dir_close(directory);
    g_assert_cmpuint(satellite_files, ==, 2);

    test_provider_stop(omm_provider);
    test_provider_stop(tle_provider);
    g_remove(shared_path);
    g_remove(large_path);
    g_remove(config);
    g_free(omm_hits);
    g_free(tle_hits);
    g_free(shared_path);
    g_free(large_path);
    g_free(config);
    g_free(satdata);
}

static void
test_update_all_reverse_epoch_and_priority_tie(void)
{
    const gchar *omm_json =
        "[{\"OBJECT_NAME\":\"Older OMM satellite\",\"NORAD_CAT_ID\":88889,"
        "\"EPOCH\":\"2024-01-02T03:04:05Z\",\"MEAN_MOTION\":14.0,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":100,\"ARG_OF_PERICENTER\":200,"
        "\"MEAN_ANOMALY\":10},"
        "{\"OBJECT_NAME\":\"Equal epoch satellite\",\"NORAD_CAT_ID\":88890,"
        "\"EPOCH\":\"2025-01-03T00:00:00Z\",\"MEAN_MOTION\":14.5,"
        "\"ECCENTRICITY\":0.002,\"INCLINATION\":46,"
        "\"RA_OF_ASC_NODE\":101,\"ARG_OF_PERICENTER\":201,"
        "\"MEAN_ANOMALY\":11}]";
    const gchar *tle_text =
        "Newer TLE satellite\n"
        "1 88889U          25004.00000000  .00073094  13844-3  66816-4 0     2\n"
        "2 88889  51.6400 120.0000 0001000 240.0000  10.0000 15.50000000   102\n"
        "Tied TLE satellite\n"
        "1 88890U          25003.00000000  .00073094  13844-3  66816-4 0     3\n"
        "2 88890  51.6400 120.0000 0001000 240.0000  10.0000 16.50000000   105\n";
    TestProvider *omm_provider = test_provider_start(omm_json, "0");
    TestProvider *tle_provider = test_provider_start(tle_text, "0");
    gchar *satdata = get_satdata_dir();
    gchar *newer_path = g_build_filename(satdata, "88889.sat", NULL);
    gchar *tie_path = g_build_filename(satdata, "88890.sat", NULL);
    gchar *config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    GPtrArray *sources;
    OrbitalSource *omm_source = g_new0(OrbitalSource, 1);
    OrbitalSource *tle_source = g_new0(OrbitalSource, 1);
    UpdateAllTestState state = {0};
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    GKeyFile *satellite;
    OmmElements *elements = NULL;
    GDateTime *expected_epoch;
    gchar *source_id;
    GError *error = NULL;
    guint i;

    g_mkdir_with_parents(satdata, 0700);
    g_remove(newer_path);
    g_remove(tie_path);
    g_remove(config);
    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;

    omm_source->id = g_strdup("high-priority-omm");
    omm_source->name = g_strdup("High priority OMM provider");
    omm_source->url = test_provider_url(omm_provider, "omm");
    omm_source->format = g_strdup("json");
    omm_source->priority = 1;
    omm_source->enabled = TRUE;
    tle_source->id = g_strdup("low-priority-tle");
    tle_source->name = g_strdup("Low priority TLE provider");
    tle_source->url = test_provider_url(tle_provider, "tle");
    tle_source->format = g_strdup("tle");
    tle_source->priority = 10;
    tle_source->enabled = TRUE;
    g_ptr_array_add(sources, omm_source);
    g_ptr_array_add(sources, tle_source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);

    state.loop = loop;
    orbital_source_scheduler_update_now_async(NULL, NULL, update_all_done,
                                              &state);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);

    g_assert_cmpuint(state.summary.sources_attempted, ==, 2);
    g_assert_cmpuint(state.summary.sources_successful, ==, 2);
    g_assert_cmpuint(state.summary.records_added, ==, 2);
    g_assert_cmpuint(state.summary.records_updated, ==, 1);
    g_assert_cmpuint(state.summary.records_unchanged, ==, 1);
    g_assert_cmpuint(state.issue_count, ==, 0);

    satellite = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(satellite, newer_path,
                                            G_KEY_FILE_NONE, &error));
    g_assert_no_error(error);
    g_assert_true(omm_elements_from_key_file(satellite, "OrbitalElements",
                                             &elements, &error));
    g_assert_no_error(error);
    g_assert_cmpstr(elements->source_format, ==, "TLE");
    g_assert_cmpfloat(elements->mean_motion, ==, 15.5);
    expected_epoch = g_date_time_new_utc(2025, 1, 4, 0, 0, 0);
    g_assert_cmpint(g_date_time_compare(elements->epoch, expected_epoch), ==, 0);
    g_date_time_unref(expected_epoch);
    source_id = g_key_file_get_string(satellite, "OrbitalElements",
                                      "SOURCE_ID", &error);
    g_assert_no_error(error);
    g_assert_cmpstr(source_id, ==, "low-priority-tle");
    g_free(source_id);
    omm_elements_free(elements);
    elements = NULL;
    g_key_file_unref(satellite);

    satellite = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(satellite, tie_path,
                                            G_KEY_FILE_NONE, &error));
    g_assert_no_error(error);
    g_assert_true(omm_elements_from_key_file(satellite, "OrbitalElements",
                                             &elements, &error));
    g_assert_no_error(error);
    g_assert_cmpstr(elements->source_format, ==, "JSON");
    g_assert_cmpfloat(elements->mean_motion, ==, 14.5);
    source_id = g_key_file_get_string(satellite, "OrbitalElements",
                                      "SOURCE_ID", &error);
    g_assert_no_error(error);
    g_assert_cmpstr(source_id, ==, "high-priority-omm");
    g_free(source_id);
    omm_elements_free(elements);
    g_key_file_unref(satellite);

    test_provider_stop(omm_provider);
    test_provider_stop(tle_provider);
    g_remove(newer_path);
    g_remove(tie_path);
    g_remove(config);
    g_free(newer_path);
    g_free(tie_path);
    g_free(config);
    g_free(satdata);
}

static void
test_update_all_provider_failure_preserves_records(void)
{
    const gchar *bad_response = "not valid JSON";
    const gchar *good_response =
        "[{\"OBJECT_NAME\":\"Successful provider satellite\","
        "\"NORAD_CAT_ID\":88891,\"EPOCH\":\"2025-02-01T00:00:00Z\","
        "\"MEAN_MOTION\":15.2,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":100,"
        "\"ARG_OF_PERICENTER\":200,\"MEAN_ANOMALY\":10}]";
    const gchar *existing_record =
        "[{\"OBJECT_NAME\":\"Existing satellite\",\"NORAD_CAT_ID\":88892,"
        "\"EPOCH\":\"2024-01-01T00:00:00Z\",\"MEAN_MOTION\":13.8,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":100,\"ARG_OF_PERICENTER\":200,"
        "\"MEAN_ANOMALY\":10}]";
    TestProvider *bad_provider = test_provider_start(bad_response, "0");
    TestProvider *good_provider = test_provider_start(good_response, "0");
    gchar *satdata = get_satdata_dir();
    gchar *existing_path = g_build_filename(satdata, "88892.sat", NULL);
    gchar *new_path = g_build_filename(satdata, "88891.sat", NULL);
    gchar *config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    GPtrArray *sources;
    OrbitalSource *bad_source = g_new0(OrbitalSource, 1);
    OrbitalSource *good_source = g_new0(OrbitalSource, 1);
    OmmImportSummary import_summary;
    GPtrArray *import_issues = NULL;
    UpdateAllTestState state = {0};
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    GKeyFile *satellite;
    GError *error = NULL;
    guint i;

    g_mkdir_with_parents(satdata, 0700);
    g_remove(existing_path);
    g_remove(new_path);
    g_remove(config);
    g_assert_true(omm_import_orbital_data(existing_record, -1,
                                          OMM_FORMAT_JSON, satdata,
                                          "seed-provider", 1,
                                          &import_summary, &import_issues,
                                          &error));
    g_assert_no_error(error);
    g_assert_cmpuint(import_summary.added, ==, 1);
    g_ptr_array_unref(import_issues);

    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;
    bad_source->id = g_strdup("malformed-json-provider");
    bad_source->name = g_strdup("Malformed JSON provider");
    bad_source->url = test_provider_url(bad_provider, "malformed");
    bad_source->format = g_strdup("json");
    bad_source->priority = 1;
    bad_source->enabled = TRUE;
    good_source->id = g_strdup("good-json-provider");
    good_source->name = g_strdup("Good JSON provider");
    good_source->url = test_provider_url(good_provider, "valid");
    good_source->format = g_strdup("json");
    good_source->priority = 2;
    good_source->enabled = TRUE;
    g_ptr_array_add(sources, bad_source);
    g_ptr_array_add(sources, good_source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);

    state.loop = loop;
    orbital_source_scheduler_update_now_async(NULL, NULL, update_all_done,
                                              &state);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);

    g_assert_cmpuint(state.summary.sources_attempted, ==, 2);
    g_assert_cmpuint(state.summary.sources_successful, ==, 1);
    g_assert_cmpuint(state.summary.sources_failed, ==, 1);
    g_assert_cmpuint(state.summary.records_added, ==, 1);
    g_assert_cmpuint(state.issue_count, >, 0);
    g_assert_true(g_file_test(new_path, G_FILE_TEST_IS_REGULAR));

    satellite = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(satellite, existing_path,
                                            G_KEY_FILE_NONE, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(g_key_file_get_double(satellite, "OrbitalElements",
                                            "MEAN_MOTION", &error), ==, 13.8);
    g_assert_no_error(error);
    g_key_file_unref(satellite);

    test_provider_stop(bad_provider);
    test_provider_stop(good_provider);
    g_remove(existing_path);
    g_remove(new_path);
    g_remove(config);
    g_free(existing_path);
    g_free(new_path);
    g_free(config);
    g_free(satdata);
}

typedef struct
{
    GMainLoop *loop;
    OrbitalUpdateSummary summary;
    gchar *issue;
} ConnectionTimeoutUpdateState;

static void
connection_timeout_update_done(OrbitalUpdateSummary *summary,
                               GPtrArray *issues,
                               gpointer user_data)
{
    ConnectionTimeoutUpdateState *state = user_data;
    guint i;

    state->summary = *summary;
    for (i = 0; issues != NULL && i < issues->len; i++)
    {
        gchar *next = g_strdup_printf("%s%s%s",
                                      state->issue != NULL ? state->issue : "",
                                      state->issue != NULL ? "\n" : "",
                                      (gchar *) g_ptr_array_index(issues, i));
        g_free(state->issue);
        state->issue = next;
    }
    g_main_loop_quit(state->loop);
}

static void
test_update_all_connection_timeout_isolation(void)
{
    const gint catnum = 88896;
    const gchar *initial =
        "[{\"OBJECT_NAME\":\"Timeout isolation satellite\","
        "\"NORAD_CAT_ID\":88896,\"EPOCH\":\"2024-01-01T00:00:00Z\","
        "\"MEAN_MOTION\":13.8,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":100,"
        "\"ARG_OF_PERICENTER\":200,\"MEAN_ANOMALY\":10}]";
    const gchar *updated =
        "[{\"OBJECT_NAME\":\"Timeout isolation satellite\","
        "\"NORAD_CAT_ID\":88896,\"EPOCH\":\"2025-02-01T00:00:00Z\","
        "\"MEAN_MOTION\":15.7,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":110,"
        "\"ARG_OF_PERICENTER\":210,\"MEAN_ANOMALY\":20}]";
    const gchar *script =
        "import socket,sys,time\n"
        "listener=socket.socket(); listener.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)\n"
        "listener.bind(('127.0.0.1',0)); listener.listen(0)\n"
        "client=socket.socket(); client.connect(listener.getsockname())\n"
        "open(sys.argv[1],'w').write(str(listener.getsockname()[1]))\n"
        "time.sleep(20)\n";
    TestProvider *good_provider = test_provider_start(updated, "0");
    gchar *directory = g_dir_make_tmp("gpredict-timeout-update-XXXXXX", NULL);
    gchar *server_path = g_build_filename(directory, "backlog.py", NULL);
    gchar *port_path = g_build_filename(directory, "port", NULL);
    gchar *argv[] = {(gchar *) "python3", server_path, port_path, NULL};
    GSubprocess *server;
    GError *error = NULL;
    gchar *port = NULL;
    gchar *satdata = get_satdata_dir();
    gchar *satfile = g_strdup_printf("%s%c%d.sat", satdata,
                                     G_DIR_SEPARATOR, catnum);
    gchar *config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    GPtrArray *sources;
    OrbitalSource *dns_source = g_new0(OrbitalSource, 1);
    OrbitalSource *timeout_source = g_new0(OrbitalSource, 1);
    OrbitalSource *good_source = g_new0(OrbitalSource, 1);
    OmmImportSummary import_summary;
    GPtrArray *import_issues = NULL;
    ConnectionTimeoutUpdateState state = {0};
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    GKeyFile *satellite;
    GPtrArray *saved_sources;
    guint attempt;
    guint i;
    gboolean found_timeout = FALSE;
    gboolean found_dns_timeout = FALSE;
    ResolverTimeoutFixture resolver_fixture = {0};

    g_assert_true(g_file_set_contents(server_path, script, -1, &error));
    g_assert_no_error(error);
    server = g_subprocess_newv((const gchar *const *) argv,
                               G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);
    for (attempt = 0; attempt < 100; attempt++)
    {
        g_usleep(10000);
        if (g_file_get_contents(port_path, &port, NULL, NULL))
            break;
    }
    g_assert_nonnull(port);

    g_mkdir_with_parents(satdata, 0700);
    g_remove(satfile);
    g_remove(config);
    g_assert_true(omm_import_orbital_data(initial, -1, OMM_FORMAT_JSON,
                                          satdata, "seed-provider", 1,
                                          &import_summary, &import_issues,
                                          &error));
    g_assert_no_error(error);
    g_assert_cmpuint(import_summary.added, ==, 1);
    g_ptr_array_unref(import_issues);
    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;
    dns_source->id = g_strdup("dns-timeout-provider");
    dns_source->name = g_strdup("DNS timeout provider");
    dns_source->url = g_strdup("http://dns-timeout.test/blocked");
    dns_source->format = g_strdup("json");
    dns_source->priority = 0;
    dns_source->enabled = TRUE;
    g_ptr_array_add(sources, dns_source);
    timeout_source->id = g_strdup("tcp-timeout-provider");
    timeout_source->name = g_strdup("TCP timeout provider");
    timeout_source->url = g_strdup_printf("http://127.0.0.1:%s/blocked",
                                          g_strstrip(port));
    timeout_source->format = g_strdup("json");
    timeout_source->priority = 1;
    timeout_source->enabled = TRUE;
    good_source->id = g_strdup("timeout-isolation-success");
    good_source->name = g_strdup("Successful provider");
    good_source->url = test_provider_url(good_provider, "newer");
    good_source->format = g_strdup("json");
    good_source->priority = 2;
    good_source->enabled = TRUE;
    g_ptr_array_add(sources, timeout_source);
    g_ptr_array_add(sources, good_source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);

    state.loop = loop;
    orbital_source_set_resolver_test_hook(resolver_timeout_fixture,
                                          &resolver_fixture);
    orbital_source_scheduler_update_now_async(NULL, NULL,
                                              connection_timeout_update_done,
                                              &state);
    g_main_loop_run(loop);
    orbital_source_set_resolver_test_hook(NULL, NULL);
    g_main_loop_unref(loop);
    g_assert_cmpuint(state.summary.sources_attempted, ==, 3);
    g_assert_cmpuint(state.summary.sources_successful, ==, 1);
    g_assert_cmpuint(state.summary.sources_failed, ==, 2);
    g_assert_cmpuint(state.summary.records_updated, ==, 1);
    g_assert_nonnull(state.issue);
    g_assert_nonnull(strstr(state.issue, "TCP connection timeout"));
    g_assert_nonnull(strstr(state.issue, "DNS resolution timeout"));
    g_assert_cmpuint(resolver_fixture.calls, ==, 1);

    satellite = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(satellite, satfile,
                                            G_KEY_FILE_NONE, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(g_key_file_get_double(satellite, "OrbitalElements",
                                            "MEAN_MOTION", &error), ==, 15.7);
    g_assert_no_error(error);
    {
        gchar *saved_id = g_key_file_get_string(satellite, "OrbitalElements",
                                                "SOURCE_ID", &error);
        g_assert_no_error(error);
        g_assert_cmpstr(saved_id, ==, "timeout-isolation-success");
        g_free(saved_id);
    }
    g_key_file_unref(satellite);

    saved_sources = orbital_sources_load();
    for (i = 0; i < saved_sources->len; i++)
    {
        OrbitalSource *saved = g_ptr_array_index(saved_sources, i);
        if (g_strcmp0(saved->id, "tcp-timeout-provider") == 0)
        {
            found_timeout = saved->last_error != NULL &&
                strstr(saved->last_error, "TCP connection timeout") != NULL;
        }
        else if (g_strcmp0(saved->id, "dns-timeout-provider") == 0)
        {
            found_dns_timeout = saved->last_error != NULL &&
                strstr(saved->last_error, "DNS resolution timeout") != NULL;
        }
    }
    g_assert_true(found_timeout);
    g_assert_true(found_dns_timeout);
    g_ptr_array_unref(saved_sources);

    g_subprocess_force_exit(server);
    g_subprocess_wait(server, NULL, NULL);
    g_object_unref(server);
    test_provider_stop(good_provider);
    g_remove(satfile);
    g_remove(config);
    g_remove(server_path);
    g_remove(port_path);
    g_rmdir(directory);
    g_free(state.issue);
    g_free(port);
    g_free(satfile);
    g_free(config);
    g_free(satdata);
    g_free(server_path);
    g_free(port_path);
    g_free(directory);
}

typedef struct
{
    GMainLoop *loop;
    GCancellable *cancellable;
    OrbitalUpdateSummary summary;
    gboolean saw_processing;
} ProcessingCancellationState;

static void
cancel_during_processing_progress(const gchar *source_name,
                                  const gchar *status,
                                  guint completed,
                                  guint total,
                                  gpointer user_data)
{
    ProcessingCancellationState *state = user_data;
    (void)source_name;
    (void)completed;
    (void)total;

    if (g_strcmp0(status, "Parsing and merging") == 0)
    {
        state->saw_processing = TRUE;
        g_cancellable_cancel(state->cancellable);
    }
}

static void
cancel_during_processing_done(OrbitalUpdateSummary *summary,
                              GPtrArray *issues,
                              gpointer user_data)
{
    ProcessingCancellationState *state = user_data;
    (void)issues;
    state->summary = *summary;
    g_main_loop_quit(state->loop);
}

static void
test_update_all_cancellation_during_processing(void)
{
    const guint record_count = 10000;
    GString *json = g_string_new("[");
    TestProvider *provider;
    gchar *satdata = get_satdata_dir();
    gchar *config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    gchar *first_path = g_build_filename(satdata, "500000.sat", NULL);
    gchar *last_path = g_build_filename(satdata, "509999.sat", NULL);
    GPtrArray *sources;
    OrbitalSource *source = g_new0(OrbitalSource, 1);
    ProcessingCancellationState state = {0};
    GError *error = NULL;
    guint i;

    for (i = 0; i < record_count; i++)
    {
        if (i != 0)
            g_string_append_c(json, ',');
        g_string_append_printf(
            json,
            "{\"NORAD_CAT_ID\":%u,\"EPOCH\":\"2025-01-02T03:04:05Z\","
            "\"MEAN_MOTION\":15.0,\"ECCENTRICITY\":0.001,"
            "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":120,"
            "\"ARG_OF_PERICENTER\":240,\"MEAN_ANOMALY\":10}",
            500000 + i);
    }
    g_string_append_c(json, ']');
    provider = test_provider_start(json->str, "0");
    g_string_free(json, TRUE);
    g_mkdir_with_parents(satdata, 0700);
    g_remove(first_path);
    g_remove(last_path);
    g_remove(config);

    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;
    source->id = g_strdup("processing-cancellation-provider");
    source->name = g_strdup("Processing cancellation provider");
    source->url = test_provider_url(provider, "large");
    source->format = g_strdup("json");
    source->priority = 1;
    source->enabled = TRUE;
    g_ptr_array_add(sources, source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);

    state.loop = g_main_loop_new(NULL, FALSE);
    state.cancellable = g_cancellable_new();
    orbital_source_scheduler_update_now_async(
        state.cancellable, cancel_during_processing_progress,
        cancel_during_processing_done, &state);
    g_main_loop_run(state.loop);
    g_main_loop_unref(state.loop);

    g_assert_true(state.saw_processing);
    g_assert_true(state.summary.cancelled);
    g_assert_false(g_file_test(first_path, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(last_path, G_FILE_TEST_EXISTS));
    g_object_unref(state.cancellable);

    test_provider_stop(provider);
    g_remove(first_path);
    g_remove(last_path);
    g_remove(config);
    g_free(first_path);
    g_free(last_path);
    g_free(config);
    g_free(satdata);
}


static guint
fake_timer_add(guint seconds, GSourceFunc callback, gpointer data)
{
    (void)data;
    fake_scheduled_interval = seconds;
    fake_scheduled_callback = callback;
    fake_timer_add_count++;
    return 17;
}

static gboolean
fake_timer_remove(guint timer_id)
{
    g_assert_cmpuint(timer_id, ==, 17);
    fake_timer_remove_count++;
    return TRUE;
}

static void
test_scheduler_timer_lifecycle_and_exclusion(void)
{
    const gchar *json =
        "[{\"OBJECT_NAME\":\"Scheduled satellite\",\"NORAD_CAT_ID\":76543,"
        "\"EPOCH\":\"2024-01-02T03:04:05Z\",\"MEAN_MOTION\":15.5,"
        "\"ECCENTRICITY\":0.001,\"INCLINATION\":45,"
        "\"RA_OF_ASC_NODE\":120,\"ARG_OF_PERICENTER\":240,"
        "\"MEAN_ANOMALY\":10}]";
    TestProvider *enabled_provider = test_provider_start(json, "0.5");
    TestProvider *disabled_provider = test_provider_start(json, "0");
    gchar *satdata = get_satdata_dir();
    gchar *config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    gchar *enabled_satellite = g_build_filename(satdata, "76543.sat", NULL);
    GPtrArray *sources;
    OrbitalSource *enabled_source = g_new0(OrbitalSource, 1);
    OrbitalSource *disabled_source = g_new0(OrbitalSource, 1);
    GError *error = NULL;
    UpdateAllTestState state = {0};
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    gchar *enabled_hits = NULL;
    guint i;

    g_mkdir_with_parents(satdata, 0700);
    g_remove(config);
    g_remove(enabled_satellite);
    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        ((OrbitalSource *) g_ptr_array_index(sources, i))->enabled = FALSE;
    enabled_source->id = g_strdup("scheduled-enabled");
    enabled_source->name = g_strdup("Enabled scheduled source");
    enabled_source->url = test_provider_url(enabled_provider, "data");
    enabled_source->format = g_strdup("json");
    enabled_source->priority = 1;
    enabled_source->enabled = TRUE;
    disabled_source->id = g_strdup("scheduled-disabled");
    disabled_source->name = g_strdup("Disabled scheduled source");
    disabled_source->url = test_provider_url(disabled_provider, "data");
    disabled_source->format = g_strdup("json");
    disabled_source->priority = 2;
    disabled_source->enabled = FALSE;
    g_ptr_array_add(sources, enabled_source);
    g_ptr_array_add(sources, disabled_source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);
    g_assert_true(orbital_sources_save_auto_interval(300, TRUE, &error));
    g_assert_no_error(error);

    fake_scheduled_callback = NULL;
    fake_scheduled_interval = 0;
    fake_timer_add_count = 0;
    fake_timer_remove_count = 0;
    orbital_source_scheduler_set_timer_functions(fake_timer_add,
                                                 fake_timer_remove);
    orbital_source_scheduler_start();
    g_assert_cmpuint(fake_timer_add_count, ==, 1);
    g_assert_cmpuint(fake_scheduled_interval, ==, 300);
    g_assert_nonnull(fake_scheduled_callback);
    state.loop = loop;
    fake_scheduled_callback(NULL);
    g_assert_true(orbital_source_scheduler_is_running());

    orbital_source_scheduler_update_now_async(NULL, NULL, update_all_done,
                                              &state);
    g_assert_cmpuint(state.summary.sources_failed, ==, 1);
    g_assert_cmpuint(state.issue_count, ==, 1);
    while (orbital_source_scheduler_is_running())
        g_main_context_iteration(NULL, TRUE);
    g_assert_true(g_file_test(enabled_satellite, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_get_contents(enabled_provider->hits_file,
                                      &enabled_hits, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(enabled_hits, "/data"));
    g_assert_false(g_file_test(disabled_provider->hits_file,
                               G_FILE_TEST_EXISTS));

    fake_scheduled_callback(NULL);
    g_assert_true(orbital_source_scheduler_is_running());
    orbital_source_scheduler_stop();
    while (orbital_source_scheduler_is_running())
        g_main_context_iteration(NULL, TRUE);
    g_assert_cmpuint(fake_timer_remove_count, ==, 1);

    g_assert_true(orbital_sources_save_auto_interval(300, FALSE, &error));
    g_assert_no_error(error);
    orbital_source_scheduler_start();
    g_assert_cmpuint(fake_timer_add_count, ==, 1);
    g_assert_cmpuint(fake_timer_remove_count, ==, 1);
    orbital_source_scheduler_stop();
    orbital_source_scheduler_set_timer_functions(NULL, NULL);
    g_main_loop_unref(loop);

    test_provider_stop(enabled_provider);
    test_provider_stop(disabled_provider);
    g_remove(enabled_satellite);
    g_remove(config);
    g_free(enabled_hits);
    g_free(enabled_satellite);
    g_free(config);
    g_free(satdata);
}

int
main(int argc, char **argv)
{
    gchar *test_config;

    if (argc == 3 && g_strcmp0(argv[1], "--resolver-probe") == 0)
        return resolver_probe_child(argv[2]);

    test_config = g_dir_make_tmp("gpredict-test-config-XXXXXX", NULL);
    g_test_init(&argc, &argv, NULL);
    g_assert_nonnull(test_config);
    g_setenv("XDG_CONFIG_HOME", test_config, TRUE);
    g_test_add_func("/omm/csv/dynamic-columns-large-id",
                    test_csv_dynamic_columns_and_large_id);
    g_test_add_func("/omm/csv/defaults-invalid-record",
                    test_csv_celestrak_defaults_and_bad_record);
    g_test_add_func("/omm/csv/malformed-quoting",
                    test_csv_rejects_malformed_quoting);
    g_test_add_func("/omm/csv/catalogue-id-range",
                    test_csv_catalogue_id_range);
    g_test_add_func("/omm/storage/key-file-roundtrip-adapter",
                    test_key_file_roundtrip_and_sgp_adapter);
    g_test_add_func("/omm/import/add-update-metadata",
                    test_import_add_update_and_preserve_metadata);
    g_test_add_func("/omm/import/epoch-priority-invalid-matrix",
                    test_import_epoch_priority_tiebreak_and_invalid_mixture);
    g_test_add_func("/omm/import/legacy-tle-metadata",
                    test_import_updates_legacy_tle_and_preserves_it);
    g_test_add_func("/omm/propagation/sgp4-sdp4-equivalence",
                    test_omm_sgp4_sdp4_numerical_equivalence);
    g_test_add_func("/omm/formats/json-xml-kvn",
                    test_json_xml_kvn_format_support);
    g_test_add_func("/omm/formats/malformed-responses",
                    test_malformed_orbital_format_responses);
    g_test_add_func("/orbital/source/builtins",
                    test_builtin_orbital_sources);
    g_test_add_func("/orbital/source/config",
                    test_source_configuration_priority_and_cache);
    g_test_add_func("/orbital/downloader/mock-http",
                    test_mock_http_download);
    g_test_add_func("/orbital/downloader/tcp-connection-timeout",
                    test_tcp_connection_timeout_classification);
    g_test_add_func("/orbital/downloader/tls-handshake-timeout",
                    test_tls_handshake_timeout_classification);
    g_test_add_func("/orbital/downloader/dns-resolution-timeout",
                    test_dns_resolution_timeout_classification);
#ifdef __linux__
    g_test_add_func("/orbital/downloader/libcurl-stalled-dns-and-cancel",
                    test_libcurl_stalled_dns_deadline_and_cancellation);
#endif
    g_test_add_func("/orbital/update-all/tle-omm-two-provider",
                    test_two_provider_update_all_pipeline);
    g_test_add_func("/orbital/update-all/reverse-epoch-priority-tie",
                    test_update_all_reverse_epoch_and_priority_tie);
    g_test_add_func("/orbital/update-all/provider-failure-preserves-data",
                    test_update_all_provider_failure_preserves_records);
    g_test_add_func("/orbital/update-all/connection-timeout-isolation",
                    test_update_all_connection_timeout_isolation);
    g_test_add_func("/orbital/update-all/cancel-during-processing",
                    test_update_all_cancellation_during_processing);
    g_test_add_func("/orbital/scheduler/timer-lifecycle",
                    test_scheduler_timer_lifecycle_and_exclusion);
    g_test_add_func("/orbital/scheduler/concurrent-operation-exclusion",
                    test_scheduler_concurrent_operation_exclusion);
    g_test_add_func("/orbital/scheduler/shutdown-during-download",
                    test_shutdown_during_download);
    g_test_add_func("/orbital/scheduler/shutdown-during-parse",
                    test_shutdown_during_parse);
    g_test_add_func("/orbital/scheduler/shutdown-during-persistence",
                    test_shutdown_during_persist);
    g_test_add_func("/orbital/scheduler/shutdown-after-persistence-commit",
                    test_shutdown_after_persist);
    g_test_add_func("/orbital/scheduler/shutdown-automatic-update",
                    test_shutdown_automatic_update);
    g_test_add_func("/orbital/scheduler/shutdown-individual-update",
                    test_shutdown_individual_update);
    g_test_add_func("/orbital/scheduler/shutdown-pending-completion",
                    test_shutdown_pending_completion);
    g_test_add_func("/omm/large/json-10000",
                    test_large_json_dataset);
    g_test_add_func("/omm/large/multi-source-persist-10000",
                    test_large_multi_source_import_pipeline);
    {
        gint result = g_test_run();
        gchar *app_config = g_build_filename(test_config, "Gpredict", NULL);
        gchar *satdata = g_build_filename(app_config, "satdata", NULL);
        gchar *sources = g_build_filename(satdata,
                                           "orbital-sources.conf", NULL);
        g_remove(sources);
        g_rmdir(satdata);
        g_rmdir(app_config);
        g_rmdir(test_config);
        g_free(sources);
        g_free(satdata);
        g_free(app_config);
        g_free(test_config);
        return result;
    }
}
