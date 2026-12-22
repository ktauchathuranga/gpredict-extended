/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
#include <errno.h>
#include <math.h>
#include <string.h>

#include <glib.h>
#include <libxml/parser.h>
#include <libxml/xpath.h>

#include "omm-elements.h"
#include "nxjson/nxjson.h"

#define OMM_MAX_NORAD_CAT_ID G_GUINT64_CONSTANT(999999999)

enum
{
    FIELD_OBJECT_NAME,
    FIELD_OBJECT_ID,
    FIELD_CENTER_NAME,
    FIELD_REF_FRAME,
    FIELD_TIME_SYSTEM,
    FIELD_MEAN_ELEMENT_THEORY,
    FIELD_EPOCH,
    FIELD_MEAN_MOTION,
    FIELD_ECCENTRICITY,
    FIELD_INCLINATION,
    FIELD_RA_OF_ASC_NODE,
    FIELD_ARG_OF_PERICENTER,
    FIELD_MEAN_ANOMALY,
    FIELD_EPHEMERIS_TYPE,
    FIELD_CLASSIFICATION_TYPE,
    FIELD_NORAD_CAT_ID,
    FIELD_ELEMENT_SET_NO,
    FIELD_REV_AT_EPOCH,
    FIELD_BSTAR,
    FIELD_MEAN_MOTION_DOT,
    FIELD_MEAN_MOTION_DDOT,
    FIELD_COUNT
};

static const gchar *field_names[FIELD_COUNT] = {
    "OBJECT_NAME",
    "OBJECT_ID",
    "CENTER_NAME",
    "REF_FRAME",
    "TIME_SYSTEM",
    "MEAN_ELEMENT_THEORY",
    "EPOCH",
    "MEAN_MOTION",
    "ECCENTRICITY",
    "INCLINATION",
    "RA_OF_ASC_NODE",
    "ARG_OF_PERICENTER",
    "MEAN_ANOMALY",
    "EPHEMERIS_TYPE",
    "CLASSIFICATION_TYPE",
    "NORAD_CAT_ID",
    "ELEMENT_SET_NO",
    "REV_AT_EPOCH",
    "BSTAR",
    "MEAN_MOTION_DOT",
    "MEAN_MOTION_DDOT"
};

static gboolean parse_uint_field(const gchar *text, guint64 max_value,
                                guint64 *result);

static GQuark
omm_elements_error_quark(void)
{
    return g_quark_from_static_string("omm-elements-error");
}

static gboolean
validate_elements(const OmmElements *elements, GError **error)
{
    if (elements == NULL || elements->norad_cat_id == 0 ||
        elements->norad_cat_id > OMM_MAX_NORAD_CAT_ID)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 6,
                            "NORAD_CAT_ID is outside the supported range");
        return FALSE;
    }

    if (elements->epoch == NULL ||
        g_ascii_strcasecmp(elements->center_name ? elements->center_name : "",
                           "EARTH") != 0 ||
        g_ascii_strcasecmp(elements->ref_frame ? elements->ref_frame : "",
                           "TEME") != 0 ||
        g_ascii_strcasecmp(elements->time_system ? elements->time_system : "",
                           "UTC") != 0 ||
        g_ascii_strcasecmp(elements->mean_element_theory ?
                           elements->mean_element_theory : "", "SGP4") != 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 6,
                            "OMM metadata must specify Earth, TEME, UTC, and SGP4");
        return FALSE;
    }

    if (!isfinite(elements->mean_motion) || elements->mean_motion <= 0.0 ||
        !isfinite(elements->eccentricity) || elements->eccentricity < 0.0 ||
        elements->eccentricity >= 1.0 ||
        !isfinite(elements->inclination) || elements->inclination < 0.0 ||
        elements->inclination > 180.0 ||
        !isfinite(elements->ra_of_asc_node) ||
        elements->ra_of_asc_node < 0.0 || elements->ra_of_asc_node > 360.0 ||
        !isfinite(elements->arg_of_pericenter) ||
        elements->arg_of_pericenter < 0.0 ||
        elements->arg_of_pericenter > 360.0 ||
        !isfinite(elements->mean_anomaly) || elements->mean_anomaly < 0.0 ||
        elements->mean_anomaly > 360.0 ||
        (elements->has_bstar && !isfinite(elements->bstar)) ||
        (elements->has_mean_motion_dot &&
         !isfinite(elements->mean_motion_dot)) ||
        (elements->has_mean_motion_ddot &&
         !isfinite(elements->mean_motion_ddot)))
    {
        g_set_error_literal(error, omm_elements_error_quark(), 6,
                            "OMM orbital elements contain invalid values");
        return FALSE;
    }

    return TRUE;
}

void
omm_elements_free(OmmElements *elements)
{
    if (elements == NULL)
        return;

    g_free(elements->object_name);
    g_free(elements->object_id);
    g_free(elements->center_name);
    g_free(elements->ref_frame);
    g_free(elements->time_system);
    g_free(elements->mean_element_theory);
    g_free(elements->classification_type);
    g_clear_pointer(&elements->epoch, g_date_time_unref);
    g_free(elements->source_format);
    g_free(elements->source);
    g_free(elements);
}

static gboolean
get_required_string(GKeyFile *key_file, const gchar *group,
                   const gchar *key, gchar **value, GError **error)
{
    *value = g_key_file_get_string(key_file, group, key, error);
    if (*value == NULL)
        return FALSE;

    return TRUE;
}

static gboolean
get_optional_double(GKeyFile *key_file, const gchar *group,
                    const gchar *key, gboolean *present,
                    gdouble *value, GError **error)
{
    if (!g_key_file_has_key(key_file, group, key, NULL))
    {
        *present = FALSE;
        return TRUE;
    }

    *value = g_key_file_get_double(key_file, group, key, error);
    if (error != NULL && *error != NULL)
        return FALSE;
    if (!isfinite(*value))
    {
        g_set_error(error, omm_elements_error_quark(), 7,
                    "%s is not finite", key);
        return FALSE;
    }
    *present = TRUE;
    return TRUE;
}

gboolean
omm_elements_from_key_file(GKeyFile *key_file, const gchar *group,
                           OmmElements **output, GError **error)
{
    OmmElements *elements;
    guint64 catid;
    gchar *format;
    gchar *epoch_text = NULL;
    GTimeZone *utc;
    GError *local_error = NULL;

    g_return_val_if_fail(key_file != NULL, FALSE);
    g_return_val_if_fail(group != NULL, FALSE);
    g_return_val_if_fail(output != NULL, FALSE);
    g_return_val_if_fail(error == NULL || *error == NULL, FALSE);
    *output = NULL;

    format = g_key_file_get_string(key_file, group, "FORMAT", &local_error);
    if (format == NULL || g_ascii_strcasecmp(format, "OMM") != 0)
    {
        if (local_error == NULL)
            g_set_error(&local_error, omm_elements_error_quark(), 7,
                        "Unsupported orbital element format '%s'",
                        format != NULL ? format : "(missing)");
        g_free(format);
        g_propagate_error(error, local_error);
        return FALSE;
    }
    g_free(format);

    elements = g_new0(OmmElements, 1);
    if (!get_required_string(key_file, group, "NORAD_CAT_ID",
                             &epoch_text, &local_error))
        goto fail;
    if (!parse_uint_field(epoch_text, OMM_MAX_NORAD_CAT_ID, &catid) ||
        catid == 0)
    {
        g_set_error_literal(&local_error, omm_elements_error_quark(), 7,
                            "Invalid stored NORAD_CAT_ID");
        g_clear_pointer(&epoch_text, g_free);
        goto fail;
    }
    elements->norad_cat_id = (guint32) catid;
    g_free(epoch_text);
    epoch_text = NULL;

#define READ_STRING(field_name, key_name, required) \
    G_STMT_START { \
        if (required) { \
            if (!get_required_string(key_file, group, key_name, \
                                     &elements->field_name, &local_error)) \
                goto fail; \
        } else if (g_key_file_has_key(key_file, group, key_name, NULL)) { \
            elements->field_name = g_key_file_get_string( \
                key_file, group, key_name, &local_error); \
            if (elements->field_name == NULL) \
                goto fail; \
        } \
    } G_STMT_END
#define READ_DOUBLE(field_name, key_name) \
    G_STMT_START { \
        elements->field_name = g_key_file_get_double( \
            key_file, group, key_name, &local_error); \
        if (local_error != NULL) \
            goto fail; \
    } G_STMT_END
#define READ_UINT(field_name, key_name, has_field) \
    G_STMT_START { \
        if (g_key_file_has_key(key_file, group, key_name, NULL)) { \
            guint64 stored_value = g_key_file_get_uint64( \
                key_file, group, key_name, &local_error); \
            if (local_error != NULL) \
                goto fail; \
            if (stored_value > G_MAXUINT32) { \
                g_set_error(&local_error, omm_elements_error_quark(), 7, \
                            "%s exceeds the supported range", key_name); \
                goto fail; \
            } \
            elements->field_name = (guint32) stored_value; \
            elements->has_field = TRUE; \
        } \
    } G_STMT_END

    READ_STRING(center_name, "CENTER_NAME", TRUE);
    READ_STRING(ref_frame, "REF_FRAME", TRUE);
    READ_STRING(time_system, "TIME_SYSTEM", TRUE);
    READ_STRING(mean_element_theory, "MEAN_ELEMENT_THEORY", TRUE);
    READ_STRING(object_name, "OBJECT_NAME", FALSE);
    READ_STRING(object_id, "OBJECT_ID", FALSE);
    READ_STRING(classification_type, "CLASSIFICATION_TYPE", FALSE);
    READ_STRING(source_format, "SOURCE_FORMAT", FALSE);
    READ_STRING(source, "SOURCE", FALSE);
    if (!get_required_string(key_file, group, "EPOCH",
                             &epoch_text, &local_error))
        goto fail;
    utc = g_time_zone_new_utc();
    elements->epoch = g_date_time_new_from_iso8601(epoch_text, utc);
    g_time_zone_unref(utc);
    g_free(epoch_text);
    epoch_text = NULL;
    if (elements->epoch == NULL)
    {
        g_set_error_literal(&local_error, omm_elements_error_quark(), 7,
                            "Invalid stored EPOCH");
        goto fail;
    }

    READ_DOUBLE(mean_motion, "MEAN_MOTION");
    READ_DOUBLE(eccentricity, "ECCENTRICITY");
    READ_DOUBLE(inclination, "INCLINATION");
    READ_DOUBLE(ra_of_asc_node, "RA_OF_ASC_NODE");
    READ_DOUBLE(arg_of_pericenter, "ARG_OF_PERICENTER");
    READ_DOUBLE(mean_anomaly, "MEAN_ANOMALY");
    if (!get_optional_double(key_file, group, "BSTAR",
                             &elements->has_bstar, &elements->bstar,
                             &local_error) ||
        !get_optional_double(key_file, group, "MEAN_MOTION_DOT",
                             &elements->has_mean_motion_dot,
                             &elements->mean_motion_dot, &local_error) ||
        !get_optional_double(key_file, group, "MEAN_MOTION_DDOT",
                             &elements->has_mean_motion_ddot,
                             &elements->mean_motion_ddot, &local_error))
        goto fail;
    if (g_key_file_has_key(key_file, group, "EPHEMERIS_TYPE", NULL))
    {
        elements->ephemeris_type =
            g_key_file_get_integer(key_file, group, "EPHEMERIS_TYPE",
                                   &local_error);
        if (local_error != NULL)
            goto fail;
        elements->has_ephemeris_type = TRUE;
    }
    READ_UINT(element_set_no, "ELEMENT_SET_NO", has_element_set_no);
    READ_UINT(rev_at_epoch, "REV_AT_EPOCH", has_rev_at_epoch);
#undef READ_STRING
#undef READ_DOUBLE
#undef READ_UINT

    if (!validate_elements(elements, &local_error))
        goto fail;

    *output = elements;
    return TRUE;

fail:
    g_free(epoch_text);
    omm_elements_free(elements);
    g_propagate_error(error, local_error);
    return FALSE;
}

void
omm_elements_to_key_file(const OmmElements *elements, GKeyFile *key_file,
                         const gchar *group)
{
    gchar *epoch_text;

    g_return_if_fail(elements != NULL);
    g_return_if_fail(key_file != NULL);
    g_return_if_fail(group != NULL);

    g_key_file_set_string(key_file, group, "FORMAT", "OMM");
    g_key_file_set_uint64(key_file, group, "NORAD_CAT_ID",
                          elements->norad_cat_id);
    g_key_file_set_string(key_file, group, "CENTER_NAME", elements->center_name);
    g_key_file_set_string(key_file, group, "REF_FRAME", elements->ref_frame);
    g_key_file_set_string(key_file, group, "TIME_SYSTEM", elements->time_system);
    g_key_file_set_string(key_file, group, "MEAN_ELEMENT_THEORY",
                          elements->mean_element_theory);
    epoch_text = g_date_time_format(elements->epoch,
                                    "%Y-%m-%dT%H:%M:%S.%fZ");
    g_key_file_set_string(key_file, group, "EPOCH", epoch_text);
    g_free(epoch_text);
    g_key_file_set_double(key_file, group, "MEAN_MOTION", elements->mean_motion);
    g_key_file_set_double(key_file, group, "ECCENTRICITY", elements->eccentricity);
    g_key_file_set_double(key_file, group, "INCLINATION", elements->inclination);
    g_key_file_set_double(key_file, group, "RA_OF_ASC_NODE",
                          elements->ra_of_asc_node);
    g_key_file_set_double(key_file, group, "ARG_OF_PERICENTER",
                          elements->arg_of_pericenter);
    g_key_file_set_double(key_file, group, "MEAN_ANOMALY",
                          elements->mean_anomaly);

#define SET_OPTIONAL_STRING(key, field) \
    G_STMT_START { \
        if (elements->field != NULL) \
            g_key_file_set_string(key_file, group, key, elements->field); \
        else \
            g_key_file_remove_key(key_file, group, key, NULL); \
    } G_STMT_END
#define SET_OPTIONAL_DOUBLE(key, has_field, field) \
    G_STMT_START { \
        if (elements->has_field) \
            g_key_file_set_double(key_file, group, key, elements->field); \
        else \
            g_key_file_remove_key(key_file, group, key, NULL); \
    } G_STMT_END

    SET_OPTIONAL_STRING("OBJECT_NAME", object_name);
    SET_OPTIONAL_STRING("OBJECT_ID", object_id);
    SET_OPTIONAL_STRING("CLASSIFICATION_TYPE", classification_type);
    SET_OPTIONAL_STRING("SOURCE_FORMAT", source_format);
    SET_OPTIONAL_STRING("SOURCE", source);
    SET_OPTIONAL_DOUBLE("BSTAR", has_bstar, bstar);
    SET_OPTIONAL_DOUBLE("MEAN_MOTION_DOT", has_mean_motion_dot,
                        mean_motion_dot);
    SET_OPTIONAL_DOUBLE("MEAN_MOTION_DDOT", has_mean_motion_ddot,
                        mean_motion_ddot);
#undef SET_OPTIONAL_STRING
#undef SET_OPTIONAL_DOUBLE

    if (elements->has_ephemeris_type)
        g_key_file_set_integer(key_file, group, "EPHEMERIS_TYPE",
                               elements->ephemeris_type);
    else
        g_key_file_remove_key(key_file, group, "EPHEMERIS_TYPE", NULL);
    if (elements->has_element_set_no)
        g_key_file_set_uint64(key_file, group, "ELEMENT_SET_NO",
                              elements->element_set_no);
    else
        g_key_file_remove_key(key_file, group, "ELEMENT_SET_NO", NULL);
    if (elements->has_rev_at_epoch)
        g_key_file_set_uint64(key_file, group, "REV_AT_EPOCH",
                              elements->rev_at_epoch);
    else
        g_key_file_remove_key(key_file, group, "REV_AT_EPOCH", NULL);
}

gdouble
omm_elements_epoch_to_julian_date(const OmmElements *elements)
{
    gdouble unix_seconds;

    g_return_val_if_fail(elements != NULL && elements->epoch != NULL, NAN);
    unix_seconds = (gdouble) g_date_time_to_unix(elements->epoch) +
        (gdouble) g_date_time_get_microsecond(elements->epoch) / 1000000.0;
    return 2440587.5 + unix_seconds / 86400.0;
}

gboolean
omm_elements_to_tle(const OmmElements *elements, tle_t *tle, GError **error)
{
    gint year;
    gint year_day;
    gint hour;
    gint minute;
    gdouble seconds;

    g_return_val_if_fail(tle != NULL, FALSE);
    g_return_val_if_fail(error == NULL || *error == NULL, FALSE);

    if (!validate_elements(elements, error))
        return FALSE;
    if ((elements->has_element_set_no &&
         elements->element_set_no > G_MAXINT) ||
        (elements->has_rev_at_epoch && elements->rev_at_epoch > G_MAXINT))
    {
        g_set_error_literal(error, omm_elements_error_quark(), 8,
                            "OMM integer metadata exceeds propagation limits");
        return FALSE;
    }

    memset(tle, 0, sizeof(*tle));
    tle->catnr = (gint) elements->norad_cat_id;
    tle->epoch_julian = omm_elements_epoch_to_julian_date(elements);
    tle->has_julian_epoch = 1;
    year = g_date_time_get_year(elements->epoch);
    year_day = g_date_time_get_day_of_year(elements->epoch);
    hour = g_date_time_get_hour(elements->epoch);
    minute = g_date_time_get_minute(elements->epoch);
    seconds = (gdouble) g_date_time_get_seconds(elements->epoch) +
        (gdouble) g_date_time_get_microsecond(elements->epoch) / 1000000.0;

    tle->epoch_year = (guint) year;
    tle->epoch_day = (guint) year_day;
    tle->epoch_fod = ((hour * 60.0 + minute) * 60.0 + seconds) / 86400.0;
    tle->epoch = (year % 100) * 1000.0 + year_day + tle->epoch_fod;
    /* SGP4 stores half n-dot and one sixth n-double-dot, as encoded in TLE. */
    tle->xndt2o = elements->has_mean_motion_dot ?
        elements->mean_motion_dot / 2.0 : 0.0;
    tle->xndd6o = elements->has_mean_motion_ddot ?
        elements->mean_motion_ddot / 6.0 : 0.0;
    tle->bstar = elements->has_bstar ? elements->bstar : 0.0;
    tle->xincl = elements->inclination;
    tle->xnodeo = elements->ra_of_asc_node;
    tle->eo = MAX(elements->eccentricity, 1.0e-6);
    tle->omegao = elements->arg_of_pericenter;
    tle->xmo = elements->mean_anomaly;
    tle->xno = elements->mean_motion;
    tle->elset = elements->has_element_set_no ?
        (gint) elements->element_set_no : 0;
    tle->revnum = elements->has_rev_at_epoch ?
        (gint) elements->rev_at_epoch : 0;
    tle->status = OP_STAT_UNKNOWN;
    if (elements->object_name != NULL)
        g_strlcpy(tle->sat_name, elements->object_name,
                  sizeof(tle->sat_name));
    if (elements->object_id != NULL)
        g_strlcpy(tle->idesg, elements->object_id, sizeof(tle->idesg));

    return TRUE;
}

static void
free_csv_row(gpointer data)
{
    g_ptr_array_unref((GPtrArray *) data);
}

static void
append_csv_field(GPtrArray *row, GString *field)
{
    g_ptr_array_add(row, g_string_free(field, FALSE));
}

static void
append_csv_row(GPtrArray *rows, GPtrArray *row, GString *field)
{
    if (row->len > 0 || field->len > 0)
    {
        append_csv_field(row, field);
        g_ptr_array_add(rows, row);
    }
    else
    {
        g_string_free(field, TRUE);
        g_ptr_array_unref(row);
    }
}

static GPtrArray *
parse_csv_rows(const gchar *csv, gsize length, GError **error)
{
    GPtrArray *rows;
    GPtrArray *row;
    GString *field;
    gboolean quoted = FALSE;
    gboolean after_quote = FALSE;
    gsize i;

    rows = g_ptr_array_new_with_free_func(free_csv_row);
    row = g_ptr_array_new_with_free_func(g_free);
    field = g_string_new(NULL);

    for (i = 0; i < length; i++)
    {
        gchar c = csv[i];

        if (quoted)
        {
            if (c == '\0')
            {
                g_set_error(error, omm_elements_error_quark(), 1,
                            "NUL byte in CSV at byte %" G_GSIZE_FORMAT, i);
                goto fail;
            }
            else if (c == '"')
            {
                if (i + 1 < length && csv[i + 1] == '"')
                {
                    g_string_append_c(field, '"');
                    i++;
                }
                else
                {
                    quoted = FALSE;
                    after_quote = TRUE;
                }
            }
            else if (c == '\r' && i + 1 < length && csv[i + 1] == '\n')
            {
                g_string_append_c(field, '\n');
                i++;
            }
            else if (c == '\r')
            {
                g_set_error(error, omm_elements_error_quark(), 1,
                            "Bare carriage return in quoted CSV field at byte %"
                            G_GSIZE_FORMAT, i);
                goto fail;
            }
            else
                g_string_append_c(field, c);

            continue;
        }

        if (after_quote)
        {
            if (c == ',')
            {
                append_csv_field(row, field);
                field = g_string_new(NULL);
                after_quote = FALSE;
            }
            else if (c == '\n' || (c == '\r' && i + 1 < length &&
                                   csv[i + 1] == '\n'))
            {
                if (c == '\r')
                    i++;
                append_csv_row(rows, row, field);
                row = g_ptr_array_new_with_free_func(g_free);
                field = g_string_new(NULL);
                after_quote = FALSE;
            }
            else
            {
                g_set_error(error, omm_elements_error_quark(), 1,
                            "Unexpected character after quoted CSV field at byte %"
                            G_GSIZE_FORMAT, i);
                goto fail;
            }
        }
        else if (c == '\0')
        {
            g_set_error(error, omm_elements_error_quark(), 1,
                        "NUL byte in CSV at byte %" G_GSIZE_FORMAT, i);
            goto fail;
        }
        else if (c == '"')
        {
            if (field->len != 0)
            {
                g_set_error(error, omm_elements_error_quark(), 1,
                            "Quote in unquoted CSV field at byte %" G_GSIZE_FORMAT,
                            i);
                goto fail;
            }
            quoted = TRUE;
        }
        else if (c == ',')
        {
            append_csv_field(row, field);
            field = g_string_new(NULL);
        }
        else if (c == '\n' || (c == '\r' && i + 1 < length &&
                               csv[i + 1] == '\n'))
        {
            if (c == '\r')
                i++;
            append_csv_row(rows, row, field);
            row = g_ptr_array_new_with_free_func(g_free);
            field = g_string_new(NULL);
        }
        else if (c == '\r')
        {
            g_set_error(error, omm_elements_error_quark(), 1,
                        "Bare carriage return in CSV at byte %" G_GSIZE_FORMAT,
                        i);
            goto fail;
        }
        else
            g_string_append_c(field, c);
    }

    if (quoted)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 1,
                            "Unterminated quoted CSV field");
        goto fail;
    }

    append_csv_row(rows, row, field);
    return rows;

fail:
    g_string_free(field, TRUE);
    g_ptr_array_unref(row);
    g_ptr_array_unref(rows);
    return NULL;
}

static gchar *
trimmed_copy(const gchar *value)
{
    gchar *copy = g_strdup(value);
    g_strstrip(copy);
    return copy;
}

static gboolean
field_is_empty(const gchar *value)
{
    gchar *trimmed = trimmed_copy(value);
    gboolean empty = (*trimmed == '\0' || g_ascii_strcasecmp(trimmed, "null") == 0);

    g_free(trimmed);
    return empty;
}

static const gchar *
record_field(GPtrArray *row, const guint indexes[FIELD_COUNT], guint field)
{
    if (indexes[field] == G_MAXUINT || indexes[field] >= row->len)
        return NULL;

    return g_ptr_array_index(row, indexes[field]);
}

static gboolean
parse_double_field(const gchar *text, gdouble *result)
{
    gchar *trimmed;
    gchar *end;
    gdouble value;

    if (text == NULL || field_is_empty(text))
        return FALSE;

    trimmed = trimmed_copy(text);
    errno = 0;
    value = g_ascii_strtod(trimmed, &end);
    if (errno == ERANGE || end == trimmed || *end != '\0' || !isfinite(value))
    {
        g_free(trimmed);
        return FALSE;
    }

    *result = value;
    g_free(trimmed);
    return TRUE;
}

static gboolean
parse_uint_field(const gchar *text, guint64 max_value, guint64 *result)
{
    gchar *trimmed;
    gchar *end;
    guint64 value;
    const gchar *p;

    if (text == NULL || field_is_empty(text))
        return FALSE;

    trimmed = trimmed_copy(text);
    for (p = trimmed; *p != '\0'; p++)
    {
        if (!g_ascii_isdigit(*p))
        {
            g_free(trimmed);
            return FALSE;
        }
    }

    errno = 0;
    value = g_ascii_strtoull(trimmed, &end, 10);
    if (errno == ERANGE || end == trimmed || *end != '\0' || value > max_value)
    {
        g_free(trimmed);
        return FALSE;
    }

    *result = value;
    g_free(trimmed);
    return TRUE;
}

static gboolean
check_provider_metadata(GPtrArray *row, const guint indexes[FIELD_COUNT],
                        GError **error)
{
    static const struct
    {
        guint field;
        const gchar *value;
    } implied[] = {
        {FIELD_CENTER_NAME, "EARTH"},
        {FIELD_REF_FRAME, "TEME"},
        {FIELD_TIME_SYSTEM, "UTC"},
        {FIELD_MEAN_ELEMENT_THEORY, "SGP4"}
    };
    guint i;

    for (i = 0; i < G_N_ELEMENTS(implied); i++)
    {
        const gchar *value = record_field(row, indexes, implied[i].field);

        if (value != NULL && !field_is_empty(value))
        {
            gchar *trimmed = trimmed_copy(value);
            gboolean matches = g_ascii_strcasecmp(trimmed, implied[i].value) == 0;

            g_free(trimmed);
            if (!matches)
            {
                g_set_error(error, omm_elements_error_quark(), 2,
                            "Unsupported %s value '%s'",
                            field_names[implied[i].field], value);
                return FALSE;
            }
        }
    }

    return TRUE;
}

static gchar *
get_celestrak_metadata(GPtrArray *row, const guint indexes[FIELD_COUNT],
                       guint field, const gchar *default_value)
{
    const gchar *value = record_field(row, indexes, field);

    return value == NULL || field_is_empty(value) ?
        g_strdup(default_value) : trimmed_copy(value);
}

static gboolean
parse_record_fields(GHashTable *fields, const gchar *format,
                    OmmElements **output, GError **error)
{
    OmmElements *elements = g_new0(OmmElements, 1);
    const gchar *value;
    gchar *epoch_text = NULL;
    GTimeZone *utc;
    guint64 integer;

    value = g_hash_table_lookup(fields, "NORAD_CAT_ID");
    if (!parse_uint_field(value, OMM_MAX_NORAD_CAT_ID, &integer) ||
        integer == 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 3,
                            "NORAD_CAT_ID must be an integer from 1 to 999999999");
        goto fail;
    }
    elements->norad_cat_id = (guint32) integer;

    value = g_hash_table_lookup(fields, "EPOCH");
    if (value == NULL || field_is_empty(value))
    {
        g_set_error_literal(error, omm_elements_error_quark(), 3,
                            "EPOCH must be an ISO-8601 timestamp");
        goto fail;
    }
    epoch_text = trimmed_copy(value);
    utc = g_time_zone_new_utc();
    elements->epoch = g_date_time_new_from_iso8601(epoch_text, utc);
    g_time_zone_unref(utc);
    g_free(epoch_text);
    epoch_text = NULL;
    if (elements->epoch == NULL)
    {
        g_set_error(error, omm_elements_error_quark(), 3,
                    "Invalid EPOCH value '%s'", value);
        goto fail;
    }

    if (!parse_double_field(g_hash_table_lookup(fields, "MEAN_MOTION"),
                            &elements->mean_motion) ||
        elements->mean_motion <= 0.0)
        goto invalid_number;
    if (!parse_double_field(g_hash_table_lookup(fields, "ECCENTRICITY"),
                            &elements->eccentricity) ||
        elements->eccentricity < 0.0 || elements->eccentricity >= 1.0)
        goto invalid_number;

    {
        const struct
        {
            const gchar *key;
            gdouble *destination;
            gdouble limit;
        } angles[] = {
            {"INCLINATION", &elements->inclination, 180.0},
            {"RA_OF_ASC_NODE", &elements->ra_of_asc_node, 360.0},
            {"ARG_OF_PERICENTER", &elements->arg_of_pericenter, 360.0},
            {"MEAN_ANOMALY", &elements->mean_anomaly, 360.0}
        };
        guint i;

        for (i = 0; i < G_N_ELEMENTS(angles); i++)
        {
            if (!parse_double_field(g_hash_table_lookup(fields, angles[i].key),
                                    angles[i].destination) ||
                *angles[i].destination < 0.0 ||
                *angles[i].destination > angles[i].limit)
            {
                g_set_error(error, omm_elements_error_quark(), 3,
                            "%s is outside its valid range", angles[i].key);
                goto fail;
            }
        }
    }

#define PARSE_OPTIONAL_DOUBLE(key, destination, present) \
    G_STMT_START { \
        value = g_hash_table_lookup(fields, key); \
        if (value != NULL && !field_is_empty(value)) { \
            if (!parse_double_field(value, destination)) { \
                g_set_error(error, omm_elements_error_quark(), 3, \
                            "%s must be a finite number", key); \
                goto fail; \
            } \
            present = TRUE; \
        } \
    } G_STMT_END

    PARSE_OPTIONAL_DOUBLE("BSTAR", &elements->bstar, elements->has_bstar);
    PARSE_OPTIONAL_DOUBLE("MEAN_MOTION_DOT", &elements->mean_motion_dot,
                          elements->has_mean_motion_dot);
    PARSE_OPTIONAL_DOUBLE("MEAN_MOTION_DDOT", &elements->mean_motion_ddot,
                          elements->has_mean_motion_ddot);
#undef PARSE_OPTIONAL_DOUBLE

#define COPY_OPTIONAL_STRING(key, destination) \
    G_STMT_START { \
        value = g_hash_table_lookup(fields, key); \
        if (value != NULL && !field_is_empty(value)) \
            destination = trimmed_copy(value); \
    } G_STMT_END

    COPY_OPTIONAL_STRING("OBJECT_NAME", elements->object_name);
    COPY_OPTIONAL_STRING("OBJECT_ID", elements->object_id);
    COPY_OPTIONAL_STRING("CLASSIFICATION_TYPE", elements->classification_type);
    COPY_OPTIONAL_STRING("EPHEMERIS_TYPE", epoch_text);
    if (epoch_text != NULL)
    {
        if (!parse_uint_field(epoch_text, G_MAXINT, &integer))
        {
            g_free(epoch_text);
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "EPHEMERIS_TYPE must be a non-negative integer");
            goto fail;
        }
        elements->ephemeris_type = (gint) integer;
        elements->has_ephemeris_type = TRUE;
        g_free(epoch_text);
        epoch_text = NULL;
    }
    COPY_OPTIONAL_STRING("ELEMENT_SET_NO", epoch_text);
    if (epoch_text != NULL)
    {
        if (!parse_uint_field(epoch_text, G_MAXUINT32, &integer))
        {
            g_free(epoch_text);
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "ELEMENT_SET_NO must be a non-negative integer");
            goto fail;
        }
        elements->element_set_no = (guint32) integer;
        elements->has_element_set_no = TRUE;
        g_free(epoch_text);
        epoch_text = NULL;
    }
    COPY_OPTIONAL_STRING("REV_AT_EPOCH", epoch_text);
    if (epoch_text != NULL)
    {
        if (!parse_uint_field(epoch_text, G_MAXUINT32, &integer))
        {
            g_free(epoch_text);
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "REV_AT_EPOCH must be a non-negative integer");
            goto fail;
        }
        elements->rev_at_epoch = (guint32) integer;
        elements->has_rev_at_epoch = TRUE;
        g_free(epoch_text);
        epoch_text = NULL;
    }
#undef COPY_OPTIONAL_STRING

    elements->center_name = g_strdup(
        g_hash_table_lookup(fields, "CENTER_NAME") != NULL &&
        !field_is_empty(g_hash_table_lookup(fields, "CENTER_NAME")) ?
        g_hash_table_lookup(fields, "CENTER_NAME") : "EARTH");
    g_strstrip(elements->center_name);
    elements->ref_frame = g_strdup(
        g_hash_table_lookup(fields, "REF_FRAME") != NULL &&
        !field_is_empty(g_hash_table_lookup(fields, "REF_FRAME")) ?
        g_hash_table_lookup(fields, "REF_FRAME") : "TEME");
    g_strstrip(elements->ref_frame);
    elements->time_system = g_strdup(
        g_hash_table_lookup(fields, "TIME_SYSTEM") != NULL &&
        !field_is_empty(g_hash_table_lookup(fields, "TIME_SYSTEM")) ?
        g_hash_table_lookup(fields, "TIME_SYSTEM") : "UTC");
    g_strstrip(elements->time_system);
    elements->mean_element_theory = g_strdup(
        g_hash_table_lookup(fields, "MEAN_ELEMENT_THEORY") != NULL &&
        !field_is_empty(g_hash_table_lookup(fields, "MEAN_ELEMENT_THEORY")) ?
        g_hash_table_lookup(fields, "MEAN_ELEMENT_THEORY") : "SGP4");
    g_strstrip(elements->mean_element_theory);

    if (g_ascii_strcasecmp(elements->center_name, "EARTH") != 0 ||
        g_ascii_strcasecmp(elements->ref_frame, "TEME") != 0 ||
        g_ascii_strcasecmp(elements->time_system, "UTC") != 0 ||
        g_ascii_strcasecmp(elements->mean_element_theory, "SGP4") != 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 6,
                            "OMM metadata must specify Earth, TEME, UTC, and SGP4");
        goto fail;
    }

    elements->source_format = g_strdup(format);
    if (!validate_elements(elements, error))
        goto fail;
    *output = elements;
    return TRUE;

invalid_number:
    g_set_error_literal(error, omm_elements_error_quark(), 3,
                        "MEAN_MOTION or ECCENTRICITY is missing or invalid");
fail:
    g_free(epoch_text);
    omm_elements_free(elements);
    return FALSE;
}

static gboolean
parse_record(GPtrArray *row, const guint indexes[FIELD_COUNT],
             OmmElements **output, GError **error)
{
    OmmElements *elements;
    const gchar *value;
    gchar *epoch_text;
    GTimeZone *utc;
    guint64 integer;
    guint i;

    if (!check_provider_metadata(row, indexes, error))
        return FALSE;

    elements = g_new0(OmmElements, 1);
    value = record_field(row, indexes, FIELD_NORAD_CAT_ID);
    if (!parse_uint_field(value, OMM_MAX_NORAD_CAT_ID, &integer) || integer == 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 3,
                            "NORAD_CAT_ID must be an integer from 1 to 999999999");
        goto fail;
    }
    elements->norad_cat_id = (guint32) integer;

    value = record_field(row, indexes, FIELD_EPOCH);
    if (value == NULL || field_is_empty(value))
    {
        g_set_error_literal(error, omm_elements_error_quark(), 3,
                            "EPOCH must be an ISO-8601 timestamp");
        goto fail;
    }
    epoch_text = trimmed_copy(value);
    utc = g_time_zone_new_utc();
    elements->epoch = g_date_time_new_from_iso8601(epoch_text, utc);
    g_time_zone_unref(utc);
    g_free(epoch_text);
    if (elements->epoch == NULL)
    {
        g_set_error(error, omm_elements_error_quark(), 3,
                    "Invalid EPOCH value '%s'", value);
        goto fail;
    }

    if (!parse_double_field(record_field(row, indexes, FIELD_MEAN_MOTION),
                            &elements->mean_motion) ||
        elements->mean_motion <= 0.0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 3,
                            "MEAN_MOTION must be a positive finite number");
        goto fail;
    }
    if (!parse_double_field(record_field(row, indexes, FIELD_ECCENTRICITY),
                            &elements->eccentricity) ||
        elements->eccentricity < 0.0 || elements->eccentricity >= 1.0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 3,
                            "ECCENTRICITY must be in the range [0, 1)");
        goto fail;
    }

    for (i = FIELD_INCLINATION; i <= FIELD_MEAN_ANOMALY; i++)
    {
        gdouble *destination;

        switch (i)
        {
        case FIELD_INCLINATION:
            destination = &elements->inclination;
            break;
        case FIELD_RA_OF_ASC_NODE:
            destination = &elements->ra_of_asc_node;
            break;
        case FIELD_ARG_OF_PERICENTER:
            destination = &elements->arg_of_pericenter;
            break;
        default:
            destination = &elements->mean_anomaly;
            break;
        }

        if (!parse_double_field(record_field(row, indexes, i), destination) ||
            *destination < 0.0 || *destination > 360.0 ||
            (i == FIELD_INCLINATION && *destination > 180.0))
        {
            g_set_error(error, omm_elements_error_quark(), 3,
                        "%s is outside its valid degree range",
                        field_names[i]);
            goto fail;
        }
    }

    value = record_field(row, indexes, FIELD_BSTAR);
    if (!field_is_empty(value == NULL ? "" : value))
    {
        if (!parse_double_field(value, &elements->bstar))
        {
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "BSTAR must be a finite number");
            goto fail;
        }
        elements->has_bstar = TRUE;
    }

    value = record_field(row, indexes, FIELD_MEAN_MOTION_DOT);
    if (!field_is_empty(value == NULL ? "" : value))
    {
        if (!parse_double_field(value, &elements->mean_motion_dot))
        {
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "MEAN_MOTION_DOT must be a finite number");
            goto fail;
        }
        elements->has_mean_motion_dot = TRUE;
    }

    value = record_field(row, indexes, FIELD_MEAN_MOTION_DDOT);
    if (!field_is_empty(value == NULL ? "" : value))
    {
        if (!parse_double_field(value, &elements->mean_motion_ddot))
        {
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "MEAN_MOTION_DDOT must be a finite number");
            goto fail;
        }
        elements->has_mean_motion_ddot = TRUE;
    }

    value = record_field(row, indexes, FIELD_EPHEMERIS_TYPE);
    if (!field_is_empty(value == NULL ? "" : value))
    {
        if (!parse_uint_field(value, G_MAXINT, &integer))
        {
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "EPHEMERIS_TYPE must be a non-negative integer");
            goto fail;
        }
        elements->ephemeris_type = (gint) integer;
        elements->has_ephemeris_type = TRUE;
    }

    value = record_field(row, indexes, FIELD_ELEMENT_SET_NO);
    if (!field_is_empty(value == NULL ? "" : value))
    {
        if (!parse_uint_field(value, G_MAXUINT32, &integer))
        {
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "ELEMENT_SET_NO must be a non-negative integer");
            goto fail;
        }
        elements->element_set_no = (guint32) integer;
        elements->has_element_set_no = TRUE;
    }

    value = record_field(row, indexes, FIELD_REV_AT_EPOCH);
    if (!field_is_empty(value == NULL ? "" : value))
    {
        if (!parse_uint_field(value, G_MAXUINT32, &integer))
        {
            g_set_error_literal(error, omm_elements_error_quark(), 3,
                                "REV_AT_EPOCH must be a non-negative integer");
            goto fail;
        }
        elements->rev_at_epoch = (guint32) integer;
        elements->has_rev_at_epoch = TRUE;
    }

    value = record_field(row, indexes, FIELD_OBJECT_NAME);
    if (value != NULL && !field_is_empty(value))
        elements->object_name = trimmed_copy(value);
    value = record_field(row, indexes, FIELD_OBJECT_ID);
    if (value != NULL && !field_is_empty(value))
        elements->object_id = trimmed_copy(value);
    value = record_field(row, indexes, FIELD_CLASSIFICATION_TYPE);
    if (value != NULL && !field_is_empty(value))
        elements->classification_type = trimmed_copy(value);

    elements->source_format = g_strdup("CSV");
    elements->center_name =
        get_celestrak_metadata(row, indexes, FIELD_CENTER_NAME, "EARTH");
    elements->ref_frame =
        get_celestrak_metadata(row, indexes, FIELD_REF_FRAME, "TEME");
    elements->time_system =
        get_celestrak_metadata(row, indexes, FIELD_TIME_SYSTEM, "UTC");
    elements->mean_element_theory =
        get_celestrak_metadata(row, indexes, FIELD_MEAN_ELEMENT_THEORY, "SGP4");
    *output = elements;
    return TRUE;

fail:
    omm_elements_free(elements);
    return FALSE;
}

GPtrArray *
omm_elements_parse_celestrak_csv(const gchar *csv, gssize length,
                                 GPtrArray **issues, GError **error)
{
    GPtrArray *rows = NULL;
    GPtrArray *records = NULL;
    GPtrArray *record_issues = NULL;
    GHashTable *seen_ids = NULL;
    guint indexes[FIELD_COUNT];
    guint i;
    guint field;
    gchar *header;

    g_return_val_if_fail(error == NULL || *error == NULL, NULL);
    if (issues != NULL)
        *issues = NULL;
    if (csv == NULL)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "CSV input must not be NULL");
        return NULL;
    }
    if (length < 0)
        length = (gssize) strlen(csv);

    rows = parse_csv_rows(csv, (gsize) length, error);
    if (rows == NULL)
        return NULL;
    records = g_ptr_array_new_with_free_func((GDestroyNotify) omm_elements_free);
    record_issues = g_ptr_array_new_with_free_func(g_free);
    seen_ids = g_hash_table_new(g_direct_hash, g_direct_equal);

    if (rows->len == 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "CSV input has no header row");
        goto fail;
    }

    for (field = 0; field < FIELD_COUNT; field++)
        indexes[field] = G_MAXUINT;

    {
        GPtrArray *header_row = g_ptr_array_index(rows, 0);

        if (header_row->len > 0 &&
            g_str_has_prefix((gchar *) g_ptr_array_index(header_row, 0), "\xef\xbb\xbf"))
        {
            gchar *first = g_ptr_array_index(header_row, 0);
            memmove(first, first + 3, strlen(first + 3) + 1);
        }

        for (i = 0; i < header_row->len; i++)
        {
            gchar *trimmed = trimmed_copy(g_ptr_array_index(header_row, i));

            header = g_ascii_strup(trimmed, -1);
            g_free(trimmed);
            for (field = 0; field < FIELD_COUNT; field++)
            {
                if (g_str_equal(header, field_names[field]))
                {
                    if (indexes[field] != G_MAXUINT)
                    {
                        g_set_error(error, omm_elements_error_quark(), 4,
                                    "Duplicate CSV header '%s'", header);
                        g_free(header);
                        goto fail;
                    }
                    indexes[field] = i;
                    break;
                }
            }
            g_free(header);
        }
    }

    for (field = FIELD_EPOCH; field <= FIELD_NORAD_CAT_ID; field++)
    {
        if (field == FIELD_EPHEMERIS_TYPE ||
            field == FIELD_CLASSIFICATION_TYPE)
            continue;
        if (indexes[field] == G_MAXUINT)
        {
            g_set_error(error, omm_elements_error_quark(), 4,
                        "Required CSV header '%s' is missing", field_names[field]);
            goto fail;
        }
    }

    for (i = 1; i < rows->len; i++)
    {
        GPtrArray *row = g_ptr_array_index(rows, i);
        OmmElements *elements = NULL;
        GError *row_error = NULL;
        gpointer id_key;

        if (row->len == 1 && field_is_empty(g_ptr_array_index(row, 0)))
            continue;

        if (row->len > 0 &&
            row->len <= ((GPtrArray *) g_ptr_array_index(rows, 0))->len &&
            parse_record(row, indexes, &elements, &row_error))
        {
            id_key = GUINT_TO_POINTER(elements->norad_cat_id);
            if (g_hash_table_contains(seen_ids, id_key))
            {
                g_ptr_array_add(record_issues,
                                g_strdup_printf("Record %u: duplicate NORAD_CAT_ID %u",
                                                i, elements->norad_cat_id));
                omm_elements_free(elements);
            }
            else
            {
                g_hash_table_add(seen_ids, id_key);
                g_ptr_array_add(records, elements);
            }
        }
        else
        {
            if (row_error == NULL)
                g_set_error_literal(&row_error, omm_elements_error_quark(), 5,
                                    "CSV record has more columns than the header");
            g_ptr_array_add(record_issues,
                            g_strdup_printf("Record %u: %s", i,
                                            row_error->message));
            g_clear_error(&row_error);
        }
    }

    if (issues != NULL)
        *issues = record_issues;
    else
        g_ptr_array_unref(record_issues);
    g_hash_table_unref(seen_ids);
    g_ptr_array_unref(rows);
    return records;

fail:
    g_hash_table_unref(seen_ids);
    g_ptr_array_unref(record_issues);
    g_ptr_array_unref(records);
    g_ptr_array_unref(rows);
    return NULL;
}

GPtrArray *
omm_elements_parse_json(const gchar *json, gssize length,
                        GPtrArray **issues, GError **error)
{
    gchar *copy;
    const nx_json *root;
    const nx_json *array = NULL;
    GPtrArray *records;
    GPtrArray *record_issues;
    GHashTable *seen_ids;
    guint i;

    g_return_val_if_fail(error == NULL || *error == NULL, NULL);
    if (issues != NULL)
        *issues = NULL;
    if (json == NULL)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "JSON input must not be NULL");
        return NULL;
    }
    if (length < 0)
        length = (gssize) strlen(json);
    copy = g_strndup(json, (gsize) length);
    root = nx_json_parse_utf8(copy);
    if (root == NULL)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "Malformed JSON");
        g_free(copy);
        return NULL;
    }

    if (root->type == NX_JSON_ARRAY)
        array = root;
    else if (root->type == NX_JSON_OBJECT)
    {
        array = nx_json_get(root, "data");
        if (array == NULL)
            array = nx_json_get(root, "gpredict");
        if (array == NULL)
        {
            for (i = 0; i < (guint) root->length; i++)
            {
                const nx_json *child = i == 0 ? root->child : NULL;
                (void)child;
            }
            array = root;
        }
    }

    records = g_ptr_array_new_with_free_func((GDestroyNotify) omm_elements_free);
    record_issues = g_ptr_array_new_with_free_func(g_free);
    seen_ids = g_hash_table_new(g_direct_hash, g_direct_equal);

    if (array != NULL)
    {
        if (array->type == NX_JSON_OBJECT)
        {
            const nx_json *node = array;
            GHashTable *fields = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                       g_free, g_free);
            const nx_json *child;
            OmmElements *elements = NULL;
            GError *row_error = NULL;

            for (child = node->child; child != NULL; child = child->next)
            {
                gchar *text = NULL;

                if (child->type == NX_JSON_STRING)
                    text = g_strdup(child->text_value);
                else if (child->type == NX_JSON_INTEGER ||
                         child->type == NX_JSON_BOOL)
                    text = g_strdup_printf("%lld", child->int_value);
                else if (child->type == NX_JSON_DOUBLE)
                    text = g_strdup_printf("%.17g", child->dbl_value);
                if (text != NULL)
                    g_hash_table_replace(fields, g_ascii_strup(child->key, -1),
                                         text);
            }

            if (parse_record_fields(fields, "JSON", &elements, &row_error))
            {
                g_hash_table_add(seen_ids,
                                 GUINT_TO_POINTER(elements->norad_cat_id));
                g_ptr_array_add(records, elements);
            }
            else
            {
                g_ptr_array_add(record_issues,
                                g_strdup_printf("Record 1: %s",
                                                row_error->message));
                g_clear_error(&row_error);
            }
            g_hash_table_unref(fields);
        }
        else if (array->type == NX_JSON_ARRAY)
        {
            for (i = 0; i < (guint) array->length; i++)
            {
                const nx_json *node = nx_json_item(array, i);
                GHashTable *fields;
                const nx_json *child;
                OmmElements *elements = NULL;
                GError *row_error = NULL;

                if (node == NULL || node->type != NX_JSON_OBJECT)
                {
                    g_ptr_array_add(record_issues,
                                    g_strdup_printf("Record %u: expected JSON object",
                                                    i + 1));
                    continue;
                }
                fields = g_hash_table_new_full(g_str_hash, g_str_equal,
                                               g_free, g_free);
                for (child = node->child; child != NULL; child = child->next)
                {
                    gchar *text = NULL;
                    if (child->type == NX_JSON_STRING)
                        text = g_strdup(child->text_value);
                    else if (child->type == NX_JSON_INTEGER ||
                             child->type == NX_JSON_BOOL)
                        text = g_strdup_printf("%lld", child->int_value);
                    else if (child->type == NX_JSON_DOUBLE)
                        text = g_strdup_printf("%.17g", child->dbl_value);
                    if (text != NULL)
                        g_hash_table_replace(fields, g_ascii_strup(child->key, -1),
                                             text);
                }
                if (parse_record_fields(fields, "JSON", &elements, &row_error))
                {
                    gpointer id_key = GUINT_TO_POINTER(elements->norad_cat_id);
                    if (g_hash_table_contains(seen_ids, id_key))
                    {
                        g_ptr_array_add(record_issues,
                                        g_strdup_printf("Record %u: duplicate NORAD_CAT_ID %u",
                                                        i + 1,
                                                        elements->norad_cat_id));
                        omm_elements_free(elements);
                    }
                    else
                    {
                        g_hash_table_add(seen_ids, id_key);
                        g_ptr_array_add(records, elements);
                    }
                }
                else
                {
                    g_ptr_array_add(record_issues,
                                    g_strdup_printf("Record %u: %s", i + 1,
                                                    row_error->message));
                    g_clear_error(&row_error);
                }
                g_hash_table_unref(fields);
            }
        }
    }

    nx_json_free(root);
    g_free(copy);
    if (array == NULL)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "JSON input contains no satellite record array");
        g_ptr_array_unref(records);
        g_ptr_array_unref(record_issues);
        g_hash_table_unref(seen_ids);
        return NULL;
    }
    if (issues != NULL)
        *issues = record_issues;
    else
        g_ptr_array_unref(record_issues);
    g_hash_table_unref(seen_ids);
    return records;
}

static void
xml_collect_records(xmlNode *node, GPtrArray *records)
{
    xmlNode *child;
    gboolean has_cat_id = FALSE;

    for (child = node->children; child != NULL; child = child->next)
    {
        if (child->type == XML_ELEMENT_NODE &&
            g_ascii_strcasecmp((const gchar *) child->name,
                               "NORAD_CAT_ID") == 0)
        {
            has_cat_id = TRUE;
            break;
        }
    }
    if (has_cat_id)
        g_ptr_array_add(records, node);
    for (child = node->children; child != NULL; child = child->next)
    {
        if (child->type == XML_ELEMENT_NODE)
            xml_collect_records(child, records);
    }
}

GPtrArray *
omm_elements_parse_xml(const gchar *xml, gssize length,
                       GPtrArray **issues, GError **error)
{
    xmlDoc *doc;
    GPtrArray *nodes;
    GPtrArray *records;
    GPtrArray *record_issues;
    GHashTable *seen_ids;
    guint i;

    g_return_val_if_fail(error == NULL || *error == NULL, NULL);
    if (issues != NULL)
        *issues = NULL;
    if (xml == NULL)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "XML input must not be NULL");
        return NULL;
    }
    if (length < 0)
        length = (gssize) strlen(xml);
    doc = xmlReadMemory(xml, (int) length, "gpredict-omm.xml", NULL,
                        XML_PARSE_NONET | XML_PARSE_NOERROR |
                        XML_PARSE_NOWARNING);
    if (doc == NULL)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "Malformed XML");
        return NULL;
    }

    nodes = g_ptr_array_new();
    xml_collect_records(xmlDocGetRootElement(doc), nodes);
    records = g_ptr_array_new_with_free_func((GDestroyNotify) omm_elements_free);
    record_issues = g_ptr_array_new_with_free_func(g_free);
    seen_ids = g_hash_table_new(g_direct_hash, g_direct_equal);

    for (i = 0; i < nodes->len; i++)
    {
        xmlNode *node = g_ptr_array_index(nodes, i);
        GHashTable *fields = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                   g_free, g_free);
        xmlNode *child;
        OmmElements *elements = NULL;
        GError *row_error = NULL;

        for (child = node->children; child != NULL; child = child->next)
        {
            if (child->type == XML_ELEMENT_NODE)
            {
                xmlChar *text = xmlNodeGetContent(child);
                gchar *key = g_ascii_strup((const gchar *) child->name, -1);
                g_hash_table_replace(fields, key,
                                     text != NULL ? g_strdup((gchar *) text) :
                                                    g_strdup(""));
                xmlFree(text);
            }
        }
        if (parse_record_fields(fields, "XML", &elements, &row_error))
        {
            gpointer id_key = GUINT_TO_POINTER(elements->norad_cat_id);
            if (g_hash_table_contains(seen_ids, id_key))
            {
                g_ptr_array_add(record_issues,
                                g_strdup_printf("Record %u: duplicate NORAD_CAT_ID %u",
                                                i + 1, elements->norad_cat_id));
                omm_elements_free(elements);
            }
            else
            {
                g_hash_table_add(seen_ids, id_key);
                g_ptr_array_add(records, elements);
            }
        }
        else
        {
            g_ptr_array_add(record_issues,
                            g_strdup_printf("Record %u: %s", i + 1,
                                            row_error->message));
            g_clear_error(&row_error);
        }
        g_hash_table_unref(fields);
    }

    g_ptr_array_unref(nodes);
    xmlFreeDoc(doc);
    if (records->len == 0 && record_issues->len == 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "XML input contains no OMM satellite records");
        g_ptr_array_unref(records);
        g_ptr_array_unref(record_issues);
        g_hash_table_unref(seen_ids);
        return NULL;
    }
    if (issues != NULL)
        *issues = record_issues;
    else
        g_ptr_array_unref(record_issues);
    g_hash_table_unref(seen_ids);
    return records;
}

GPtrArray *
omm_elements_parse_kvn(const gchar *kvn, gssize length,
                       GPtrArray **issues, GError **error)
{
    gchar **lines;
    GPtrArray *sections;
    GPtrArray *records;
    GPtrArray *record_issues;
    GHashTable *seen_ids;
    GHashTable *fields = NULL;
    gchar *copy;
    guint i;
    guint record_number = 0;

    g_return_val_if_fail(error == NULL || *error == NULL, NULL);
    if (issues != NULL)
        *issues = NULL;
    if (kvn == NULL)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "KVN input must not be NULL");
        return NULL;
    }
    if (length < 0)
        length = (gssize) strlen(kvn);
    copy = g_strndup(kvn, (gsize) length);
    lines = g_strsplit(copy, "\n", -1);
    g_free(copy);
    sections = g_ptr_array_new();
    fields = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);

#define FLUSH_KVN_SECTION() \
    G_STMT_START { \
        if (g_hash_table_contains(fields, "NORAD_CAT_ID") || \
            g_hash_table_contains(fields, "OBJECT_NAME") || \
            g_hash_table_contains(fields, "EPOCH")) \
            g_ptr_array_add(sections, g_hash_table_ref(fields)); \
        fields = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free); \
    } G_STMT_END

    for (i = 0; lines[i] != NULL; i++)
    {
        gchar *line = g_strstrip(g_strdup(lines[i]));

        if (*line == '\0')
        {
            FLUSH_KVN_SECTION();
            g_free(line);
            continue;
        }
        if (g_str_has_prefix(line, "COMMENT "))
        {
            g_free(line);
            continue;
        }
        if (*line == '\r')
        {
            FLUSH_KVN_SECTION();
            g_free(line);
            continue;
        }
        {
            gchar *equals = strchr(line, '=');
            if (equals == NULL)
            {
                g_free(line);
                continue;
            }
            *equals = '\0';
            {
                gchar *key = g_ascii_strup(g_strstrip(line), -1);
                gchar *value = g_strstrip(equals + 1);

                if (g_str_equal(key, "NORAD_CAT_ID") &&
                    g_hash_table_contains(fields, "NORAD_CAT_ID"))
                    FLUSH_KVN_SECTION();
                g_hash_table_replace(fields, key, g_strdup(value));
            }
        }
        g_free(line);
    }
    FLUSH_KVN_SECTION();
#undef FLUSH_KVN_SECTION

    g_strfreev(lines);
    g_hash_table_unref(fields);

    records = g_ptr_array_new_with_free_func((GDestroyNotify) omm_elements_free);
    record_issues = g_ptr_array_new_with_free_func(g_free);
    seen_ids = g_hash_table_new(g_direct_hash, g_direct_equal);

    for (i = 0; i < sections->len; i++)
    {
        GHashTable *section = g_ptr_array_index(sections, i);
        OmmElements *elements = NULL;
        GError *row_error = NULL;

        record_number++;
        if (parse_record_fields(section, "KVN", &elements, &row_error))
        {
            gpointer id_key = GUINT_TO_POINTER(elements->norad_cat_id);
            if (g_hash_table_contains(seen_ids, id_key))
            {
                g_ptr_array_add(record_issues,
                                g_strdup_printf("Record %u: duplicate NORAD_CAT_ID %u",
                                                record_number,
                                                elements->norad_cat_id));
                omm_elements_free(elements);
            }
            else
            {
                g_hash_table_add(seen_ids, id_key);
                g_ptr_array_add(records, elements);
            }
        }
        else
        {
            g_ptr_array_add(record_issues,
                            g_strdup_printf("Record %u: %s", record_number,
                                            row_error->message));
            g_clear_error(&row_error);
        }
        g_hash_table_unref(section);
    }
    g_ptr_array_unref(sections);

    if (records->len == 0 && record_issues->len == 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "KVN input contains no OMM satellite records");
        g_ptr_array_unref(records);
        g_ptr_array_unref(record_issues);
        g_hash_table_unref(seen_ids);
        return NULL;
    }
    if (issues != NULL)
        *issues = record_issues;
    else
        g_ptr_array_unref(record_issues);
    g_hash_table_unref(seen_ids);
    return records;
}

OmmFormat
omm_elements_detect_format(const gchar *contents, gssize length)
{
    const gchar *p;
    gchar *head;

    if (contents == NULL)
        return OMM_FORMAT_UNKNOWN;
    if (length < 0)
        length = (gssize) strlen(contents);
    if (length > 4096)
        length = 4096;
    head = g_strndup(contents, (gsize) length);
    p = head;
    while (*p != '\0' && g_ascii_isspace(*p))
        p++;
    if (g_str_has_prefix(p, "\xef\xbb\xbf"))
        p += 3;
    if (*p == '[' || *p == '{')
    {
        g_free(head);
        return OMM_FORMAT_JSON;
    }
    if (*p == '<')
    {
        g_free(head);
        return OMM_FORMAT_XML;
    }
    if (g_str_has_prefix(p, "1 ") || g_str_has_prefix(p, "2 ") ||
        g_strstr_len(p, length, "\n1 ") != NULL)
    {
        g_free(head);
        return OMM_FORMAT_TLE;
    }
    if (strstr(p, "NORAD_CAT_ID") != NULL && strstr(p, "=") != NULL)
    {
        g_free(head);
        return OMM_FORMAT_KVN;
    }
    if (strstr(p, "NORAD_CAT_ID") != NULL &&
        (strchr(p, ',') != NULL || strchr(p, ';') != NULL))
    {
        g_free(head);
        return OMM_FORMAT_CSV;
    }
    g_free(head);
    return OMM_FORMAT_UNKNOWN;
}

GPtrArray *
omm_elements_parse_tle(const gchar *text, gssize length,
                       GPtrArray **issues, GError **error)
{
    GPtrArray *records = g_ptr_array_new_with_free_func(
        (GDestroyNotify) omm_elements_free);
    GPtrArray *record_issues = g_ptr_array_new_with_free_func(g_free);
    GHashTable *seen_ids = g_hash_table_new(g_direct_hash, g_direct_equal);
    gchar *input;
    gchar **lines;
    guint line_count;
    guint i;

    g_return_val_if_fail(text != NULL, NULL);
    g_return_val_if_fail(error == NULL || *error == NULL, NULL);
    if (length < 0)
        length = (gssize) strlen(text);
    input = g_strndup(text, (gsize) length);
    lines = g_strsplit(input, "\n", -1);
    g_free(input);
    line_count = g_strv_length(lines);
    for (i = 0; i < line_count; i++)
    {
        gchar *line1 = g_strstrip(lines[i]);
        gchar *line2;
        gchar line_set[3][80] = {{0}};
        tle_t tle = {0};
        OmmElements *elements;
        guint year;
        guint day;
        gdouble day_fraction;
        GDateTime *jan_first;
        GDateTime *epoch;

        if (!g_str_has_prefix(line1, "1 "))
            continue;
        if (i + 1 >= line_count ||
            !g_str_has_prefix(line2 = g_strstrip(lines[i + 1]), "2 "))
        {
            g_ptr_array_add(record_issues,
                            g_strdup_printf("TLE line %u has no matching line 2",
                                            i + 1));
            continue;
        }
        g_strlcpy(line_set[0],
                  i > 0 && !g_str_has_prefix(g_strstrip(lines[i - 1]), "1 ") ?
                  g_strstrip(lines[i - 1]) : "", sizeof(line_set[0]));
        g_strlcpy(line_set[1], line1, sizeof(line_set[1]));
        g_strlcpy(line_set[2], line2, sizeof(line_set[2]));
        if (Get_Next_Tle_Set(line_set, &tle) != 1 || tle.catnr <= 0)
        {
            g_ptr_array_add(record_issues,
                            g_strdup_printf("TLE record at line %u is invalid",
                                            i + 1));
            i++;
            continue;
        }
        if (g_hash_table_contains(seen_ids, GUINT_TO_POINTER((guint) tle.catnr)))
        {
            g_ptr_array_add(record_issues,
                            g_strdup_printf("duplicate NORAD_CAT_ID %d",
                                            tle.catnr));
            i++;
            continue;
        }
        g_hash_table_add(seen_ids, GUINT_TO_POINTER((guint) tle.catnr));

        year = (guint) (line1[18] - '0') * 10u +
            (guint) (line1[19] - '0');
        year += year < 57 ? 2000 : 1900;
        day = (guint) g_ascii_strtoull(line1 + 20, NULL, 10);
        day_fraction = g_ascii_strtod(line1 + 23, NULL);
        jan_first = g_date_time_new_utc((gint) year, 1, 1, 0, 0, 0);
        epoch = jan_first != NULL && day > 0 && day <=
            (g_date_is_leap_year((guint16) year) ? 366u : 365u) ?
            g_date_time_add_seconds(jan_first,
                                    ((gdouble) day - 1.0 + day_fraction) *
                                    86400.0) : NULL;
        g_clear_pointer(&jan_first, g_date_time_unref);
        if (epoch == NULL)
        {
            g_ptr_array_add(record_issues,
                            g_strdup_printf("TLE record at line %u has an invalid epoch",
                                            i + 1));
            i++;
            continue;
        }

        elements = g_new0(OmmElements, 1);
        elements->norad_cat_id = (guint32) tle.catnr;
        elements->object_name = g_strdup(tle.sat_name);
        elements->object_id = g_strdup(tle.idesg);
        elements->center_name = g_strdup("EARTH");
        elements->ref_frame = g_strdup("TEME");
        elements->time_system = g_strdup("UTC");
        elements->mean_element_theory = g_strdup("SGP4");
        elements->classification_type = g_strdup("U");
        elements->epoch = epoch;
        elements->mean_motion = tle.xno;
        elements->eccentricity = tle.eo;
        elements->inclination = tle.xincl;
        elements->ra_of_asc_node = tle.xnodeo;
        elements->arg_of_pericenter = tle.omegao;
        elements->mean_anomaly = tle.xmo;
        elements->bstar = tle.bstar;
        elements->has_bstar = TRUE;
        elements->mean_motion_dot = tle.xndt2o * 2.0;
        elements->has_mean_motion_dot = TRUE;
        elements->mean_motion_ddot = tle.xndd6o * 6.0;
        elements->has_mean_motion_ddot = TRUE;
        elements->has_ephemeris_type = TRUE;
        elements->ephemeris_type = 0;
        elements->has_element_set_no = TRUE;
        elements->element_set_no = (guint32) MAX(tle.elset, 0);
        elements->has_rev_at_epoch = TRUE;
        elements->rev_at_epoch = (guint32) MAX(tle.revnum, 0);
        elements->source_format = g_strdup("TLE");
        if (!validate_elements(elements, NULL))
        {
            g_ptr_array_add(record_issues,
                            g_strdup_printf("TLE record at line %u has invalid orbital values",
                                            i + 1));
            omm_elements_free(elements);
        }
        else
            g_ptr_array_add(records, elements);
        i++;
    }

    g_strfreev(lines);
    g_hash_table_unref(seen_ids);
    if (records->len == 0)
    {
        g_set_error_literal(error, omm_elements_error_quark(), 4,
                            "TLE input contains no valid orbital records");
        g_ptr_array_unref(records);
        g_ptr_array_unref(record_issues);
        return NULL;
    }
    if (issues != NULL)
        *issues = record_issues;
    else
        g_ptr_array_unref(record_issues);
    return records;
}

GPtrArray *
omm_elements_parse(const gchar *contents, gssize length, OmmFormat format,
                   GPtrArray **issues, GError **error)
{
    if (format == OMM_FORMAT_UNKNOWN)
        format = omm_elements_detect_format(contents, length);

    switch (format)
    {
    case OMM_FORMAT_CSV:
        return omm_elements_parse_celestrak_csv(contents, length, issues, error);
    case OMM_FORMAT_JSON:
        return omm_elements_parse_json(contents, length, issues, error);
    case OMM_FORMAT_XML:
        return omm_elements_parse_xml(contents, length, issues, error);
    case OMM_FORMAT_KVN:
        return omm_elements_parse_kvn(contents, length, issues, error);
    case OMM_FORMAT_TLE:
        return omm_elements_parse_tle(contents, length, issues, error);
    default:
        g_set_error(error, omm_elements_error_quark(), 4,
                    "Unsupported orbital-data format");
        return NULL;
    }
}
