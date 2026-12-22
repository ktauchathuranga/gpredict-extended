/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
#ifndef OMM_IMPORT_H
#define OMM_IMPORT_H 1

#include <gio/gio.h>
#include "omm-elements.h"

typedef struct
{
    guint records;
    guint added;
    guint updated;
    guint unchanged;
    guint invalid;
    guint duplicates;
    guint failed;
} OmmImportSummary;

gboolean omm_import_celestrak_csv_file(const gchar *csv_path,
                                       const gchar *satdata_directory,
                                       OmmImportSummary *summary,
                                       GPtrArray **issues,
                                       GError **error);
gboolean omm_import_celestrak_csv_file_cancellable(
    const gchar *csv_path, const gchar *satdata_directory,
    GCancellable *cancellable, OmmImportSummary *summary,
    GPtrArray **issues, GError **error);
gboolean omm_import_orbital_data(const gchar *contents,
                                 gssize length,
                                 OmmFormat format,
                                 const gchar *satdata_directory,
                                 const gchar *source_id,
                                 guint source_priority,
                                 OmmImportSummary *summary,
                                 GPtrArray **issues,
                                 GError **error);
gboolean omm_import_orbital_data_cancellable(const gchar *contents,
                                             gssize length,
                                             OmmFormat format,
                                             const gchar *satdata_directory,
                                             const gchar *source_id,
                                             guint source_priority,
                                             GCancellable *cancellable,
                                             OmmImportSummary *summary,
                                             GPtrArray **issues,
                                             GError **error);

#ifdef GPREDICT_TESTING
typedef enum
{
    OMM_IMPORT_TEST_BEFORE_PARSE,
    OMM_IMPORT_TEST_BEFORE_PERSIST,
    OMM_IMPORT_TEST_AFTER_PERSIST
} OmmImportTestPhase;
typedef void (*OmmImportTestHook)(OmmImportTestPhase phase, gpointer data);
void omm_import_set_test_hook(OmmImportTestHook hook, gpointer user_data);
#endif

#endif
