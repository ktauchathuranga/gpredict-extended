/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
#ifndef OMM_ELEMENTS_H
#define OMM_ELEMENTS_H 1

#include <glib.h>
#include "sgpsdp/sgp4sdp4.h"

typedef struct
{
    guint32 norad_cat_id;
    gchar *object_name;
    gchar *object_id;
    gchar *center_name;
    gchar *ref_frame;
    gchar *time_system;
    gchar *mean_element_theory;
    gchar *classification_type;
    GDateTime *epoch;           /* UTC */
    gdouble mean_motion;        /* revolutions per day */
    gdouble eccentricity;
    gdouble inclination;        /* degrees */
    gdouble ra_of_asc_node;     /* degrees */
    gdouble arg_of_pericenter;  /* degrees */
    gdouble mean_anomaly;       /* degrees */
    gdouble bstar;
    gdouble mean_motion_dot;
    gdouble mean_motion_ddot;
    gboolean has_bstar;
    gboolean has_mean_motion_dot;
    gboolean has_mean_motion_ddot;
    gboolean has_ephemeris_type;
    gint ephemeris_type;
    gboolean has_element_set_no;
    guint32 element_set_no;
    gboolean has_rev_at_epoch;
    guint32 rev_at_epoch;
    gchar *source_format;
    gchar *source;
} OmmElements;

typedef enum
{
    OMM_FORMAT_UNKNOWN = 0,
    OMM_FORMAT_CSV,
    OMM_FORMAT_JSON,
    OMM_FORMAT_XML,
    OMM_FORMAT_KVN,
    OMM_FORMAT_TLE
} OmmFormat;

void omm_elements_free(OmmElements *elements);

/*
 * Parse CelesTrak GP CSV records. Invalid individual records are omitted and
 * described in @issues; malformed CSV structure is reported through @error.
 */
GPtrArray *omm_elements_parse_celestrak_csv(const gchar *csv,
                                            gssize length,
                                            GPtrArray **issues,
                                            GError **error);
GPtrArray *omm_elements_parse_json(const gchar *json,
                                   gssize length,
                                   GPtrArray **issues,
                                   GError **error);
GPtrArray *omm_elements_parse_xml(const gchar *xml,
                                  gssize length,
                                  GPtrArray **issues,
                                  GError **error);
GPtrArray *omm_elements_parse_kvn(const gchar *kvn,
                                  gssize length,
                                  GPtrArray **issues,
                                  GError **error);
GPtrArray *omm_elements_parse_tle(const gchar *tle,
                                  gssize length,
                                  GPtrArray **issues,
                                  GError **error);
OmmFormat omm_elements_detect_format(const gchar *contents,
                                     gssize length);
GPtrArray *omm_elements_parse(const gchar *contents,
                              gssize length,
                              OmmFormat format,
                              GPtrArray **issues,
                              GError **error);
gboolean omm_elements_from_key_file(GKeyFile *key_file,
                                    const gchar *group,
                                    OmmElements **elements,
                                    GError **error);
void omm_elements_to_key_file(const OmmElements *elements,
                              GKeyFile *key_file,
                              const gchar *group);
gboolean omm_elements_to_tle(const OmmElements *elements,
                             tle_t *tle,
                             GError **error);
gdouble omm_elements_epoch_to_julian_date(const OmmElements *elements);

#endif
