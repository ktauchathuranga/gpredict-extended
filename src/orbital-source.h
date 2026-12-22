#ifndef ORBITAL_SOURCE_H
#define ORBITAL_SOURCE_H 1

#include <glib.h>
#include <gio/gio.h>

typedef struct
{
    gchar *id;
    gchar *name;
    gchar *url;
    gchar *format;
    gchar *etag;
    gchar *last_modified;
    gchar *last_attempt;
    gchar *last_success;
    gchar *last_error;
    gchar *group;
    guint priority;
    gboolean enabled;
    gboolean builtin;
} OrbitalSource;

typedef struct
{
    gchar *body;
    gsize body_length;
    gchar *content_type;
    gchar *etag;
    gchar *last_modified;
    glong http_status;
    gboolean not_modified;
} OrbitalDownloadResult;

void orbital_source_free(OrbitalSource *source);
void orbital_download_result_free(OrbitalDownloadResult *result);
GPtrArray *orbital_sources_load(void);
gboolean orbital_sources_save(GPtrArray *sources, GError **error);
guint orbital_sources_load_auto_interval(void);
gboolean orbital_sources_save_auto_interval(guint seconds, gboolean enabled,
                                            GError **error);
gboolean orbital_sources_load_auto_enabled(void);
GPtrArray *orbital_sources_add_builtin(GPtrArray *sources);
gboolean orbital_source_download_sync(const OrbitalSource *source,
                                      GCancellable *cancellable,
                                      OrbitalDownloadResult **output,
                                      GError **error);
void orbital_source_download_async(const OrbitalSource *source,
                                   GCancellable *cancellable,
                                   GAsyncReadyCallback callback,
                                   gpointer callback_data);
OrbitalDownloadResult *orbital_source_download_finish(GAsyncResult *result,
                                                      GError **error);

#ifdef GPREDICT_TESTING
typedef gboolean (*OrbitalSourceResolverTestHook)(const gchar *host,
                                                    guint attempt,
                                                    gpointer user_data);
void orbital_source_set_resolver_test_hook(
    OrbitalSourceResolverTestHook hook, gpointer user_data);
#endif

#endif
