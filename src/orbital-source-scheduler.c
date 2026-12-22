#include "orbital-source-scheduler.h"

#include "compat.h"
#include "orbital-source.h"
#include "omm-import.h"

static guint scheduler_timer = 0;
static gboolean scheduler_busy = FALSE;
static gboolean scheduler_shutting_down = FALSE;
static GCancellable *scheduler_cancellable = NULL;
static void (*refresh_callback)(void) = NULL;
static OrbitalSchedulerShutdownCallback shutdown_callback = NULL;
static gpointer shutdown_user_data = NULL;
static GMutex scheduler_lock;
static guint (*timer_add_func)(guint, GSourceFunc, gpointer) =
    g_timeout_add_seconds;
static gboolean (*timer_remove_func)(guint) = g_source_remove;
typedef struct
{
    gatomicrefcount refs;
    gint active;
    OrbitalUpdateProgressCallback callback;
    gpointer user_data;
} OrbitalProgressBridge;
static OrbitalProgressBridge *scheduler_progress = NULL;
typedef struct
{
    OrbitalProgressBridge *progress;
    OrbitalUpdateDoneCallback done_callback;
    gpointer user_data;
    gchar *source_id;
} OrbitalUpdateTaskData;
typedef struct
{
    gchar *source_name;
    gchar *status;
    guint completed;
    guint total;
    OrbitalProgressBridge *bridge;
} OrbitalProgressData;
typedef struct
{
    OrbitalUpdateSummary summary;
    GPtrArray *issues;
} OrbitalUpdateResult;

static gchar *
iso_now(void)
{
    GDateTime *now = g_date_time_new_now_utc();
    gchar *text = g_date_time_format(now, "%Y-%m-%dT%H:%M:%SZ");
    g_date_time_unref(now);
    return text;
}

static gboolean
scheduled_tick(gpointer data)
{
    (void)data;
    orbital_source_scheduler_update_now();
    return G_SOURCE_CONTINUE;
}

void
orbital_source_scheduler_update_now(void)
{
    orbital_source_scheduler_update_now_async(NULL, NULL, NULL, NULL);
}

void
orbital_source_scheduler_update_source(const gchar *source_id)
{
    orbital_source_scheduler_update_source_async(source_id, NULL, NULL, NULL,
                                                 NULL);
}

void
orbital_source_scheduler_start(void)
{
    gboolean enabled = orbital_sources_load_auto_enabled();
    guint interval = orbital_sources_load_auto_interval();

    g_mutex_lock(&scheduler_lock);
    if (scheduler_shutting_down)
    {
        g_mutex_unlock(&scheduler_lock);
        return;
    }
    if (scheduler_timer != 0)
        timer_remove_func(scheduler_timer);
    scheduler_timer = enabled ?
        timer_add_func(interval, scheduled_tick, NULL) : 0;
    g_mutex_unlock(&scheduler_lock);
}

void
orbital_source_scheduler_stop(void)
{
    GCancellable *cancellable = NULL;

    g_mutex_lock(&scheduler_lock);
    if (scheduler_timer != 0)
    {
        timer_remove_func(scheduler_timer);
        scheduler_timer = 0;
    }
    if (scheduler_cancellable != NULL)
        cancellable = g_object_ref(scheduler_cancellable);
    g_mutex_unlock(&scheduler_lock);

    if (cancellable != NULL)
    {
        g_cancellable_cancel(cancellable);
        g_object_unref(cancellable);
    }
}

void
orbital_source_scheduler_shutdown(OrbitalSchedulerShutdownCallback callback,
                                  gpointer user_data)
{
    GCancellable *cancellable = NULL;
    gboolean complete_now = FALSE;

    g_mutex_lock(&scheduler_lock);
    if (!scheduler_shutting_down)
    {
        scheduler_shutting_down = TRUE;
        if (scheduler_timer != 0)
        {
            timer_remove_func(scheduler_timer);
            scheduler_timer = 0;
        }
        refresh_callback = NULL;
        if (scheduler_progress != NULL)
            g_atomic_int_set(&scheduler_progress->active, FALSE);
        if (scheduler_cancellable != NULL)
            cancellable = g_object_ref(scheduler_cancellable);
        shutdown_callback = callback;
        shutdown_user_data = user_data;
        complete_now = !scheduler_busy;
    }
    g_mutex_unlock(&scheduler_lock);

    if (cancellable != NULL)
    {
        g_cancellable_cancel(cancellable);
        g_object_unref(cancellable);
    }
    if (complete_now)
    {
        OrbitalSchedulerShutdownCallback completed;
        gpointer completed_data;

        g_mutex_lock(&scheduler_lock);
        completed = shutdown_callback;
        completed_data = shutdown_user_data;
        shutdown_callback = NULL;
        shutdown_user_data = NULL;
        g_mutex_unlock(&scheduler_lock);
        if (completed != NULL)
            completed(completed_data);
    }
}

gboolean
orbital_source_scheduler_is_shutting_down(void)
{
    gboolean shutting_down;

    g_mutex_lock(&scheduler_lock);
    shutting_down = scheduler_shutting_down;
    g_mutex_unlock(&scheduler_lock);
    return shutting_down;
}

gboolean
orbital_source_scheduler_begin_external_operation(GCancellable **cancellable)
{
    g_return_val_if_fail(cancellable != NULL, FALSE);
    *cancellable = NULL;

    g_mutex_lock(&scheduler_lock);
    if (scheduler_busy || scheduler_shutting_down)
    {
        g_mutex_unlock(&scheduler_lock);
        return FALSE;
    }
    scheduler_busy = TRUE;
    scheduler_cancellable = g_cancellable_new();
    *cancellable = g_object_ref(scheduler_cancellable);
    g_mutex_unlock(&scheduler_lock);
    return TRUE;
}

void
orbital_source_scheduler_end_external_operation(void)
{
    OrbitalSchedulerShutdownCallback completed_shutdown = NULL;
    gpointer completed_shutdown_data = NULL;

    g_mutex_lock(&scheduler_lock);
    scheduler_busy = FALSE;
    g_clear_object(&scheduler_cancellable);
    if (scheduler_shutting_down)
    {
        completed_shutdown = shutdown_callback;
        completed_shutdown_data = shutdown_user_data;
        shutdown_callback = NULL;
        shutdown_user_data = NULL;
    }
    g_mutex_unlock(&scheduler_lock);

    if (completed_shutdown != NULL)
        completed_shutdown(completed_shutdown_data);
}

gboolean
orbital_source_scheduler_is_running(void)
{
    gboolean busy;

    g_mutex_lock(&scheduler_lock);
    busy = scheduler_busy;
    g_mutex_unlock(&scheduler_lock);
    return busy;
}

static void
progress_idle_free(OrbitalProgressData *data)
{
    g_free(data->source_name);
    g_free(data->status);
    if (g_atomic_ref_count_dec(&data->bridge->refs))
        g_free(data->bridge);
    g_free(data);
}

static gboolean
progress_idle(gpointer user_data)
{
    OrbitalProgressData *data = user_data;
    if (g_atomic_int_get(&data->bridge->active) &&
        data->bridge->callback != NULL)
        data->bridge->callback(data->source_name, data->status,
                               data->completed, data->total,
                               data->bridge->user_data);
    progress_idle_free(data);
    return G_SOURCE_REMOVE;
}

static void
report_progress(OrbitalProgressBridge *bridge,
                const gchar *source_name, const gchar *status,
                guint completed, guint total)
{
    OrbitalProgressData *data;
    if (bridge == NULL || bridge->callback == NULL)
        return;
    data = g_new0(OrbitalProgressData, 1);
    data->source_name = g_strdup(source_name);
    data->status = g_strdup(status);
    data->completed = completed;
    data->total = total;
    data->bridge = bridge;
    g_atomic_ref_count_inc(&bridge->refs);
    g_idle_add(progress_idle, data);
}

static OmmFormat
source_format(const gchar *format)
{
    if (g_strcmp0(format, "csv") == 0)
        return OMM_FORMAT_CSV;
    if (g_strcmp0(format, "json") == 0)
        return OMM_FORMAT_JSON;
    if (g_strcmp0(format, "xml") == 0)
        return OMM_FORMAT_XML;
    if (g_strcmp0(format, "kvn") == 0)
        return OMM_FORMAT_KVN;
    if (g_strcmp0(format, "tle") == 0)
        return OMM_FORMAT_TLE;
    return OMM_FORMAT_UNKNOWN;
}

static void
update_worker(GTask *task, gpointer source_object,
              gpointer task_data, GCancellable *cancellable)
{
    OrbitalUpdateTaskData *data = task_data;
    GPtrArray *sources = orbital_sources_load();
    GPtrArray *issues = g_ptr_array_new_with_free_func(g_free);
    OrbitalUpdateSummary *summary = g_new0(OrbitalUpdateSummary, 1);
    guint i;
    guint total;
    guint completed = 0;
    GError *error = NULL;
    GPtrArray *selected = g_ptr_array_new();
    gchar *satdata = get_satdata_dir();

    (void)source_object;
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *source = g_ptr_array_index(sources, i);
        if (data->source_id != NULL)
        {
            if (g_strcmp0(source->id, data->source_id) == 0)
                g_ptr_array_add(selected, source);
        }
        else if (source->enabled)
            g_ptr_array_add(selected, source);
    }
    total = selected->len;

    for (i = 0; i < selected->len && !g_cancellable_is_cancelled(cancellable); i++)
    {
        OrbitalSource *source = g_ptr_array_index(selected, i);
        OrbitalDownloadResult *download = NULL;
        gchar *attempt = iso_now();

        summary->sources_attempted++;
        g_free(source->last_attempt);
        source->last_attempt = attempt;
        report_progress(data->progress, source->name, "Downloading",
                        completed, total);
        if (!orbital_source_download_sync(source, cancellable, &download,
                                          &error))
        {
            g_free(source->last_error);
            source->last_error = g_strdup(error->message);
            g_ptr_array_add(issues, g_strdup_printf("%s: %s",
                                                    source->name,
                                                    error->message));
            summary->sources_failed++;
            g_clear_error(&error);
            report_progress(data->progress, source->name, "Failed",
                            ++completed, total);
            continue;
        }
        if (download->not_modified)
        {
            g_free(source->last_error);
            source->last_error = NULL;
            g_free(source->last_success);
            source->last_success = iso_now();
            summary->sources_unchanged++;
            summary->sources_successful++;
            report_progress(data->progress, source->name, "Unchanged",
                            ++completed, total);
            orbital_download_result_free(download);
            continue;
        }

        if (g_cancellable_is_cancelled(cancellable))
        {
            orbital_download_result_free(download);
            break;
        }

        report_progress(data->progress, source->name, "Parsing and merging",
                        completed, total);
        {
            OmmImportSummary import_summary;
            GPtrArray *import_issues = NULL;
            if (!omm_import_orbital_data_cancellable(
                    download->body, (gssize) download->body_length,
                    source_format(source->format), satdata, source->id,
                    source->priority, cancellable, &import_summary,
                    &import_issues, &error))
            {
                g_free(source->last_error);
                source->last_error = g_strdup(error->message);
                g_ptr_array_add(issues, g_strdup_printf("%s: %s",
                                                        source->name,
                                                        error->message));
                summary->sources_failed++;
                g_clear_error(&error);
                report_progress(data->progress, source->name, "Failed",
                                ++completed, total);
                orbital_download_result_free(download);
                continue;
            }
            summary->records_downloaded += import_summary.records;
            summary->records_added += import_summary.added;
            summary->records_updated += import_summary.updated;
            summary->records_unchanged += import_summary.unchanged;
            summary->records_invalid += import_summary.invalid;
            summary->records_duplicates += import_summary.duplicates;
            if (import_issues != NULL)
            {
                guint j;
                for (j = 0; j < import_issues->len; j++)
                    g_ptr_array_add(issues,
                                    g_strdup(g_ptr_array_index(import_issues, j)));
                g_ptr_array_unref(import_issues);
            }
        }
        g_free(source->last_error);
        source->last_error = NULL;
        g_free(source->last_success);
        source->last_success = iso_now();
        g_free(source->etag);
        source->etag = g_strdup(download->etag);
        g_free(source->last_modified);
        source->last_modified = g_strdup(download->last_modified);
        summary->sources_successful++;
        orbital_download_result_free(download);
        report_progress(data->progress, source->name, "Completed",
                        ++completed, total);
    }

    if (g_cancellable_is_cancelled(cancellable))
    {
        summary->cancelled = TRUE;
        g_ptr_array_add(issues, g_strdup("Update cancelled"));
    }

    if (!orbital_sources_save(sources, &error))
    {
        g_ptr_array_add(issues, g_strdup_printf(
            "Unable to save orbital source state: %s",
            error != NULL ? error->message : "unknown error"));
        summary->sources_failed++;
        g_clear_error(&error);
    }
    {
        OrbitalUpdateResult *result = g_new0(OrbitalUpdateResult, 1);
        result->summary = *summary;
        result->issues = issues;
        g_free(summary);
        g_task_return_pointer(task, result, NULL);
    }
    g_free(satdata);
    g_ptr_array_unref(selected);
    g_ptr_array_unref(sources);
}

static void
update_task_data_free(gpointer user_data)
{
    OrbitalUpdateTaskData *data = user_data;
    if (g_atomic_ref_count_dec(&data->progress->refs))
        g_free(data->progress);
    g_free(data->source_id);
    g_free(data);
}

static void
update_done(GObject *source_object, GAsyncResult *result,
            gpointer user_data)
{
    GTask *task = G_TASK(result);
    OrbitalUpdateTaskData *data = user_data;
    OrbitalUpdateResult *update_result;
    GError *error = NULL;
    void (*refresh)(void);
    OrbitalSchedulerShutdownCallback completed_shutdown = NULL;
    gpointer completed_shutdown_data = NULL;
    gboolean shutting_down;
    (void)source_object;

    update_result = g_task_propagate_pointer(task, &error);
    g_mutex_lock(&scheduler_lock);
    scheduler_busy = FALSE;
    g_clear_object(&scheduler_cancellable);
    shutting_down = scheduler_shutting_down;
    scheduler_progress = NULL;
    if (shutting_down)
    {
        refresh_callback = NULL;
        g_atomic_int_set(&data->progress->active, FALSE);
        completed_shutdown = shutdown_callback;
        completed_shutdown_data = shutdown_user_data;
        shutdown_callback = NULL;
        shutdown_user_data = NULL;
    }
    refresh = shutting_down ? NULL : refresh_callback;
    g_mutex_unlock(&scheduler_lock);
    g_atomic_int_set(&data->progress->active, FALSE);
    if (error != NULL)
    {
        GPtrArray *issues = g_ptr_array_new_with_free_func(g_free);
        OrbitalUpdateSummary summary = {0};
        g_ptr_array_add(issues, g_strdup(error->message));
        if (data->done_callback != NULL)
            data->done_callback(&summary, issues, data->user_data);
        g_ptr_array_unref(issues);
        g_clear_error(&error);
    }
    else if (update_result != NULL)
    {
        if (refresh != NULL &&
            (update_result->summary.records_added > 0 ||
            update_result->summary.records_updated > 0)
           )
            refresh();
        if (data->done_callback != NULL)
            data->done_callback(&update_result->summary,
                                update_result->issues,
                                data->user_data);
        g_ptr_array_unref(update_result->issues);
        g_free(update_result);
    }
    update_task_data_free(data);
    if (completed_shutdown != NULL)
        completed_shutdown(completed_shutdown_data);
}

static void
start_async_update(const gchar *source_id,
                   GCancellable *cancellable,
                   OrbitalUpdateProgressCallback progress_callback,
                   OrbitalUpdateDoneCallback done_callback,
                   gpointer user_data)
{
    GTask *task;
    OrbitalUpdateTaskData *data;
    GCancellable *task_cancellable;

    data = g_new0(OrbitalUpdateTaskData, 1);
    data->progress = g_new0(OrbitalProgressBridge, 1);
    g_atomic_ref_count_init(&data->progress->refs);
    g_atomic_int_set(&data->progress->active, TRUE);
    data->progress->callback = progress_callback;
    data->progress->user_data = user_data;
    data->source_id = g_strdup(source_id);
    data->done_callback = done_callback;
    data->user_data = user_data;

    g_mutex_lock(&scheduler_lock);
    if (scheduler_shutting_down || scheduler_busy)
    {
        gboolean shutting_down = scheduler_shutting_down;
        g_mutex_unlock(&scheduler_lock);
        update_task_data_free(data);
        OrbitalUpdateSummary summary = {0};
        GPtrArray *issues = g_ptr_array_new_with_free_func(g_free);
        summary.sources_failed = 1;
        g_ptr_array_add(issues, g_strdup(shutting_down ?
            "The application is shutting down" :
            "An orbital update is already running"));
        if (done_callback != NULL)
            done_callback(&summary, issues, user_data);
        g_ptr_array_unref(issues);
        return;
    }
    scheduler_busy = TRUE;
    scheduler_cancellable = cancellable != NULL ?
        g_object_ref(cancellable) : g_cancellable_new();
    task_cancellable = g_object_ref(scheduler_cancellable);
    scheduler_progress = data->progress;
    g_mutex_unlock(&scheduler_lock);

    task = g_task_new(NULL, task_cancellable, update_done, data);
    g_task_set_task_data(task, data, NULL);
    g_task_set_check_cancellable(task, FALSE);
    g_task_run_in_thread(task, update_worker);
    g_object_unref(task);
    g_object_unref(task_cancellable);
}

void
orbital_source_scheduler_set_refresh_callback(void (*callback)(void))
{
    g_mutex_lock(&scheduler_lock);
    refresh_callback = callback;
    g_mutex_unlock(&scheduler_lock);
}

void
orbital_source_scheduler_set_timer_functions(
    guint (*add_timer)(guint seconds, GSourceFunc callback, gpointer data),
    gboolean (*remove_timer)(guint timer_id))
{
    g_mutex_lock(&scheduler_lock);
    if (scheduler_timer != 0)
    {
        g_mutex_unlock(&scheduler_lock);
        g_return_if_reached();
    }
    timer_add_func = add_timer != NULL ? add_timer : g_timeout_add_seconds;
    timer_remove_func = remove_timer != NULL ? remove_timer : g_source_remove;
    g_mutex_unlock(&scheduler_lock);
}

void
orbital_source_scheduler_update_now_async(
    GCancellable *cancellable,
    OrbitalUpdateProgressCallback progress_callback,
    OrbitalUpdateDoneCallback done_callback,
    gpointer user_data)
{
    start_async_update(NULL, cancellable, progress_callback,
                       done_callback, user_data);
}

void
orbital_source_scheduler_update_source_async(
    const gchar *source_id,
    GCancellable *cancellable,
    OrbitalUpdateProgressCallback progress_callback,
    OrbitalUpdateDoneCallback done_callback,
    gpointer user_data)
{
    start_async_update(source_id, cancellable, progress_callback,
                       done_callback, user_data);
}
