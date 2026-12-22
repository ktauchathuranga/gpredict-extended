/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <string.h>

#include <glib.h>
#include <glib/gstdio.h>

#include "omm-import.h"
#include "omm-elements.h"

#define OMM_GROUP "OrbitalElements"
#define SATELLITE_GROUP "Satellite"

typedef enum
{
    STORE_ADDED,
    STORE_UPDATED,
    STORE_UNCHANGED,
    STORE_FAILED
} StoreResult;

#ifdef GPREDICT_TESTING
static OmmImportTestHook omm_import_test_hook;
static gpointer omm_import_test_hook_data;

void
omm_import_set_test_hook(OmmImportTestHook hook, gpointer user_data)
{
    omm_import_test_hook = hook;
    omm_import_test_hook_data = user_data;
}

static void
omm_import_test_notify(OmmImportTestPhase phase)
{
    if (omm_import_test_hook != NULL)
        omm_import_test_hook(phase, omm_import_test_hook_data);
}
#endif

static GQuark
omm_import_error_quark(void)
{
    return g_quark_from_static_string("omm-import-error");
}

static void
append_issue(GPtrArray *issues, const gchar *format, ...)
{
    va_list args;
    gchar *message;

    va_start(args, format);
    message = g_strdup_vprintf(format, args);
    va_end(args);
    g_ptr_array_add(issues, message);
}

static gboolean
get_stored_epoch(GKeyFile *key_file, gdouble *julian_epoch,
                 gboolean *has_epoch, GError **error)
{
    *has_epoch = FALSE;
    if (g_key_file_has_group(key_file, OMM_GROUP))
    {
        OmmElements *elements = NULL;

        if (!omm_elements_from_key_file(key_file, OMM_GROUP,
                                        &elements, error))
            return FALSE;
        *julian_epoch = omm_elements_epoch_to_julian_date(elements);
        *has_epoch = TRUE;
        omm_elements_free(elements);
        return TRUE;
    }

    if (!g_key_file_has_key(key_file, SATELLITE_GROUP, "TLE1", NULL) ||
        !g_key_file_has_key(key_file, SATELLITE_GROUP, "TLE2", NULL))
        return TRUE;

    {
        gchar *line1 = g_key_file_get_string(key_file, SATELLITE_GROUP,
                                             "TLE1", error);
        gchar *line2;

        if (line1 == NULL)
            return FALSE;
        line2 = g_key_file_get_string(key_file, SATELLITE_GROUP,
                                      "TLE2", error);
        if (line2 == NULL)
        {
            g_free(line1);
            return FALSE;
        }

        if (strlen(line1) < 32 || !g_str_has_prefix(line1, "1 ") ||
            !g_str_has_prefix(line2, "2 ") ||
            !g_ascii_isdigit(line1[18]) || !g_ascii_isdigit(line1[19]) ||
            !g_ascii_isdigit(line1[20]) || !g_ascii_isdigit(line1[21]) ||
            !g_ascii_isdigit(line1[22]))
        {
            g_free(line1);
            g_free(line2);
            g_set_error_literal(error, omm_import_error_quark(), 1,
                                "Existing TLE record is invalid");
            return FALSE;
        }

        {
            GDateTime *epoch;
            guint year = (guint) (line1[18] - '0') * 10u +
                (guint) (line1[19] - '0');
            guint day = (g_ascii_strtoull(line1 + 20, NULL, 10));
            gdouble fraction = g_ascii_strtod(line1 + 23, NULL);
            year += year < 57 ? 2000 : 1900;
            if (day == 0 || day >
                (g_date_is_leap_year((guint16) year) ? 366u : 365u) ||
                fraction < 0.0 || fraction >= 1.0)
            {
                g_free(line1);
                g_free(line2);
                g_set_error_literal(error, omm_import_error_quark(), 1,
                                    "Existing TLE record has an invalid epoch");
                return FALSE;
            }
            epoch = g_date_time_new_utc((gint) year, 1, 1, 0, 0, 0);
            if (epoch != NULL)
            {
                GDateTime *actual = g_date_time_add_seconds(
                    epoch, ((gdouble) day - 1.0 + fraction) * 86400.0);
                *julian_epoch = (gdouble) g_date_time_to_unix(actual) /
                    86400.0 + 2440587.5;
                g_date_time_unref(actual);
                g_date_time_unref(epoch);
            }
            else
            {
                g_free(line1);
                g_free(line2);
                g_set_error_literal(error, omm_import_error_quark(), 1,
                                    "Existing TLE record has an invalid epoch");
                return FALSE;
            }
        }
        g_free(line1);
        g_free(line2);
        *has_epoch = TRUE;
    }

    return TRUE;
}

static gchar *
elements_display_name(const OmmElements *elements)
{
    if (elements->object_name != NULL && *elements->object_name != '\0')
        return g_strdup(elements->object_name);
    if (elements->object_id != NULL && *elements->object_id != '\0')
        return g_strdup(elements->object_id);
    return g_strdup_printf("%u", elements->norad_cat_id);
}

static StoreResult
store_elements(const OmmElements *elements, const gchar *directory,
               const gchar *source_id, guint source_priority,
               GCancellable *cancellable, OmmImportSummary *summary,
               GPtrArray *issues)
{
    gchar *basename = g_strdup_printf("%u.sat", elements->norad_cat_id);
    gchar *path = g_build_filename(directory, basename, NULL);
    gboolean exists = g_file_test(path, G_FILE_TEST_EXISTS);
    GKeyFile *key_file = g_key_file_new();
    GError *error = NULL;
    gdouble current_epoch = 0.0;
    gboolean has_epoch = FALSE;
    guint64 current_priority = G_MAXUINT;
    StoreResult result = STORE_FAILED;

    if (exists &&
        !g_key_file_load_from_file(key_file, path,
                                   G_KEY_FILE_KEEP_COMMENTS |
                                   G_KEY_FILE_KEEP_TRANSLATIONS, &error))
    {
        append_issue(issues, "%s: unable to read existing satellite file: %s",
                     basename, error->message);
        g_clear_error(&error);
        goto done;
    }

    if (exists && !get_stored_epoch(key_file, &current_epoch, &has_epoch,
                                    &error))
    {
        append_issue(issues, "%s: cannot validate existing orbital elements: %s",
                     basename, error->message);
        g_clear_error(&error);
        goto done;
    }

    if (exists && g_key_file_has_key(key_file, OMM_GROUP,
                                     "SOURCE_PRIORITY", NULL))
    {
        GError *priority_error = NULL;
        current_priority = g_key_file_get_uint64(key_file, OMM_GROUP,
                                                  "SOURCE_PRIORITY",
                                                  &priority_error);
        if (priority_error != NULL)
        {
            g_clear_error(&priority_error);
            current_priority = G_MAXUINT;
        }
    }

    if (has_epoch)
    {
        gdouble incoming_epoch = omm_elements_epoch_to_julian_date(elements);
        if (incoming_epoch < current_epoch - 1.0e-10 ||
            (fabs(incoming_epoch - current_epoch) <= 1.0e-10 &&
             source_priority >= current_priority))
        {
            result = STORE_UNCHANGED;
            goto done;
        }
    }

    if (!g_key_file_has_key(key_file, SATELLITE_GROUP, "NAME", NULL))
    {
        gchar *name = elements_display_name(elements);
        g_key_file_set_string(key_file, SATELLITE_GROUP, "NAME", name);
        if (!g_key_file_has_key(key_file, SATELLITE_GROUP, "NICKNAME", NULL))
            g_key_file_set_string(key_file, SATELLITE_GROUP, "NICKNAME", name);
        g_free(name);
    }
    else if (!g_key_file_has_key(key_file, SATELLITE_GROUP, "NICKNAME", NULL))
    {
        gchar *name = g_key_file_get_string(key_file, SATELLITE_GROUP,
                                            "NAME", NULL);
        if (name != NULL)
            g_key_file_set_string(key_file, SATELLITE_GROUP, "NICKNAME", name);
        g_free(name);
    }

    g_key_file_set_string(key_file, SATELLITE_GROUP, "VERSION", "2.0");
    omm_elements_to_key_file(elements, key_file, OMM_GROUP);
    g_key_file_set_uint64(key_file, OMM_GROUP, "SOURCE_PRIORITY",
                          source_priority);
    if (source_id != NULL)
        g_key_file_set_string(key_file, OMM_GROUP, "SOURCE_ID", source_id);

    {
        gchar *data = g_key_file_to_data(key_file, NULL, &error);

        if (data == NULL)
        {
            append_issue(issues, "%s: unable to serialize orbital elements: %s",
                         basename, error->message);
            g_clear_error(&error);
            goto done;
        }

#ifdef GPREDICT_TESTING
        omm_import_test_notify(OMM_IMPORT_TEST_BEFORE_PERSIST);
#endif
        if (cancellable != NULL &&
            g_cancellable_set_error_if_cancelled(cancellable, &error))
        {
            g_free(data);
            goto done;
        }
        if (!g_file_set_contents(path, data, -1, &error))
        {
            append_issue(issues, "%s: unable to save orbital elements: %s",
                         basename, error->message);
            g_clear_error(&error);
            g_free(data);
            goto done;
        }
        g_free(data);
#ifdef GPREDICT_TESTING
        omm_import_test_notify(OMM_IMPORT_TEST_AFTER_PERSIST);
#endif
    }

    result = exists ? STORE_UPDATED : STORE_ADDED;

done:
    if (result == STORE_FAILED)
        summary->failed++;
    g_key_file_unref(key_file);
    g_free(path);
    g_free(basename);
    return result;
}

gboolean
omm_import_orbital_data_cancellable(const gchar *contents, gssize length,
                                    OmmFormat format,
                                    const gchar *satdata_directory,
                                    const gchar *source_id,
                                    guint source_priority,
                                    GCancellable *cancellable,
                                    OmmImportSummary *summary,
                                    GPtrArray **issues,
                                    GError **error)
{
    GPtrArray *records = NULL;
    GPtrArray *record_issues = NULL;
    GPtrArray *all_issues = NULL;
    GError *local_error = NULL;
    guint i;

    g_return_val_if_fail(contents != NULL, FALSE);
    g_return_val_if_fail(satdata_directory != NULL, FALSE);
    g_return_val_if_fail(summary != NULL, FALSE);
    g_return_val_if_fail(error == NULL || *error == NULL, FALSE);
    memset(summary, 0, sizeof(*summary));
    if (issues != NULL)
        *issues = NULL;
    if (cancellable != NULL &&
        g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;

#ifdef GPREDICT_TESTING
    omm_import_test_notify(OMM_IMPORT_TEST_BEFORE_PARSE);
#endif
    if (cancellable != NULL &&
        g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;

    records = omm_elements_parse(contents, (gssize) length,
                                 format,
                                 &record_issues, &local_error);
    if (records == NULL)
    {
        g_propagate_error(error, local_error);
        return FALSE;
    }
    if (records->len == 0)
    {
        g_set_error_literal(error, omm_import_error_quark(), 2,
                            "Input contains no valid orbital element records");
        g_ptr_array_unref(record_issues);
        g_ptr_array_unref(records);
        return FALSE;
    }
    if (cancellable != NULL &&
        g_cancellable_set_error_if_cancelled(cancellable, error))
    {
        g_ptr_array_unref(record_issues);
        g_ptr_array_unref(records);
        return FALSE;
    }

    if (g_mkdir_with_parents(satdata_directory, 0700) != 0)
    {
        g_set_error(error, omm_import_error_quark(), errno,
                    "Unable to create satellite data directory %s: %s",
                    satdata_directory, g_strerror(errno));
        g_ptr_array_unref(record_issues);
        g_ptr_array_unref(records);
        return FALSE;
    }

    summary->records = records->len;
    all_issues = g_ptr_array_new_with_free_func(g_free);
    for (i = 0; i < record_issues->len; i++)
    {
        const gchar *issue = g_ptr_array_index(record_issues, i);
        if (strstr(issue, "duplicate NORAD_CAT_ID") != NULL)
            summary->duplicates++;
        else
            summary->invalid++;
        g_ptr_array_add(all_issues, g_strdup(issue));
    }

    for (i = 0; i < records->len; i++)
    {
        OmmElements *elements = g_ptr_array_index(records, i);
        StoreResult result;

        if (cancellable != NULL &&
            g_cancellable_set_error_if_cancelled(cancellable, error))
        {
            g_ptr_array_unref(all_issues);
            g_ptr_array_unref(record_issues);
            g_ptr_array_unref(records);
            return FALSE;
        }
        if (elements->source == NULL && source_id != NULL)
            elements->source = g_strdup(source_id);
        result = store_elements(elements, satdata_directory, source_id,
                                source_priority, cancellable,
                                summary, all_issues);
        switch (result)
        {
        case STORE_ADDED:
            summary->added++;
            break;
        case STORE_UPDATED:
            summary->updated++;
            break;
        case STORE_UNCHANGED:
            summary->unchanged++;
            break;
        case STORE_FAILED:
            break;
        }
        if (cancellable != NULL &&
            g_cancellable_set_error_if_cancelled(cancellable, error))
        {
            g_ptr_array_unref(all_issues);
            g_ptr_array_unref(record_issues);
            g_ptr_array_unref(records);
            return FALSE;
        }
    }

    g_ptr_array_unref(record_issues);
    g_ptr_array_unref(records);
    if (issues != NULL)
        *issues = all_issues;
    else
        g_ptr_array_unref(all_issues);
    return TRUE;
}

gboolean
omm_import_orbital_data(const gchar *contents, gssize length,
                        OmmFormat format, const gchar *satdata_directory,
                        const gchar *source_id, guint source_priority,
                        OmmImportSummary *summary, GPtrArray **issues,
                        GError **error)
{
    return omm_import_orbital_data_cancellable(contents, length, format,
                                               satdata_directory, source_id,
                                               source_priority, NULL, summary,
                                               issues, error);
}

gboolean
omm_import_celestrak_csv_file(const gchar *csv_path,
                              const gchar *satdata_directory,
                              OmmImportSummary *summary,
                              GPtrArray **issues,
                              GError **error)
{
    return omm_import_celestrak_csv_file_cancellable(
        csv_path, satdata_directory, NULL, summary, issues, error);
}

gboolean
omm_import_celestrak_csv_file_cancellable(const gchar *csv_path,
                                          const gchar *satdata_directory,
                                          GCancellable *cancellable,
                                          OmmImportSummary *summary,
                                          GPtrArray **issues,
                                          GError **error)
{
    gchar *contents = NULL;
    gsize length = 0;
    gboolean result;
    GError *local_error = NULL;

    g_return_val_if_fail(csv_path != NULL, FALSE);
    if (cancellable != NULL &&
        g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (!g_file_get_contents(csv_path, &contents, &length, &local_error))
    {
        g_propagate_error(error, local_error);
        return FALSE;
    }
    result = omm_import_orbital_data_cancellable(
        contents, (gssize) length, OMM_FORMAT_UNKNOWN, satdata_directory,
        csv_path, G_MAXUINT, cancellable, summary, issues, error);
    g_free(contents);
    return result;
}
