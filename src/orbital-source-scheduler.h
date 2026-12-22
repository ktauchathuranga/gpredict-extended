#ifndef ORBITAL_SOURCE_SCHEDULER_H
#define ORBITAL_SOURCE_SCHEDULER_H 1

#include <glib.h>
#include <gio/gio.h>

typedef struct
{
    guint sources_attempted;
    guint sources_successful;
    guint sources_failed;
    guint sources_unchanged;
    guint records_downloaded;
    guint records_added;
    guint records_updated;
    guint records_unchanged;
    guint records_duplicates;
    guint records_invalid;
    gboolean cancelled;
} OrbitalUpdateSummary;

typedef void (*OrbitalUpdateProgressCallback)(const gchar *source_name,
                                              const gchar *status,
                                              guint completed,
                                              guint total,
                                              gpointer user_data);
typedef void (*OrbitalUpdateDoneCallback)(OrbitalUpdateSummary *summary,
                                          GPtrArray *issues,
                                          gpointer user_data);
typedef void (*OrbitalSchedulerShutdownCallback)(gpointer user_data);

void orbital_source_scheduler_start(void);
void orbital_source_scheduler_stop(void);
void orbital_source_scheduler_shutdown(
    OrbitalSchedulerShutdownCallback callback, gpointer user_data);
gboolean orbital_source_scheduler_is_shutting_down(void);
gboolean orbital_source_scheduler_begin_external_operation(
    GCancellable **cancellable);
void orbital_source_scheduler_end_external_operation(void);
void orbital_source_scheduler_update_now(void);
void orbital_source_scheduler_update_source(const gchar *source_id);
void orbital_source_scheduler_update_now_async(
    GCancellable *cancellable,
    OrbitalUpdateProgressCallback progress_callback,
    OrbitalUpdateDoneCallback done_callback,
    gpointer user_data);
void orbital_source_scheduler_update_source_async(
    const gchar *source_id,
    GCancellable *cancellable,
    OrbitalUpdateProgressCallback progress_callback,
    OrbitalUpdateDoneCallback done_callback,
    gpointer user_data);
gboolean orbital_source_scheduler_is_running(void);
void orbital_source_scheduler_set_refresh_callback(void (*callback)(void));
void orbital_source_scheduler_set_timer_functions(
    guint (*add_timer)(guint seconds, GSourceFunc callback, gpointer data),
    gboolean (*remove_timer)(guint timer_id));

#endif
