#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <math.h>

#include "compat.h"
#include "config-keys.h"
#include "gtk-sat-list.h"
#include "gtk-sat-module.h"
#include "gtk-sat-data.h"
#include "gtk-single-sat.h"
#include "menubar.h"
#include "mod-mgr.h"
#include "omm-import.h"
#include "orbital-source.h"
#include "orbital-source-scheduler.h"
#include "predict-tools.h"
#include "sat-cfg.h"

extern GtkWidget *app;

GtkWidget *menubar_test_orbital_sources_action(void);

typedef struct
{
    GSubprocess *server;
    gchar *directory;
    gchar *port_path;
    gchar *source_id;
    guint summaries;
    gboolean saw_progress;
    gboolean saw_failure;
    gboolean saw_cancellation;
    gboolean finished;
} GtkAcceptanceState;

GtkWidget *app;

static GtkWidget *
find_window(const gchar *title)
{
    GList *windows = gtk_window_list_toplevels();
    GList *iter;
    GtkWidget *found = NULL;

    for (iter = windows; iter != NULL; iter = iter->next)
    {
        GtkWidget *widget = iter->data;
        if (GTK_IS_WINDOW(widget) &&
            g_strcmp0(gtk_window_get_title(GTK_WINDOW(widget)), title) == 0)
        {
            found = widget;
            break;
        }
    }
    g_list_free(windows);
    return found;
}

static GtkWidget *
find_message_dialog(void)
{
    GList *windows = gtk_window_list_toplevels();
    GList *iter;
    GtkWidget *found = NULL;

    for (iter = windows; iter != NULL; iter = iter->next)
        if (GTK_IS_MESSAGE_DIALOG(iter->data) &&
            gtk_widget_get_visible(GTK_WIDGET(iter->data)))
        {
            found = iter->data;
            break;
        }
    g_list_free(windows);
    return found;
}

static void
activate_orbital_sources_action(void)
{
    GtkWidget *action = menubar_test_orbital_sources_action();
    gtk_menu_item_activate(GTK_MENU_ITEM(action));
    gtk_widget_destroy(action);
}

static void
collect_widgets(GtkWidget *root, GType type, GPtrArray *widgets)
{
    GList *children;
    GList *iter;

    if (g_type_is_a(G_OBJECT_TYPE(root), type))
        g_ptr_array_add(widgets, root);
    if (!GTK_IS_CONTAINER(root))
        return;
    children = gtk_container_get_children(GTK_CONTAINER(root));
    for (iter = children; iter != NULL; iter = iter->next)
        collect_widgets(GTK_WIDGET(iter->data), type, widgets);
    g_list_free(children);
}

static GtkWidget *
find_entry_in_row(GtkWidget *dialog, gint row)
{
    GPtrArray *entries = g_ptr_array_new();
    GtkWidget *found = NULL;
    guint i;

    collect_widgets(dialog, GTK_TYPE_ENTRY, entries);
    for (i = 0; i < entries->len; i++)
    {
        GtkWidget *entry = g_ptr_array_index(entries, i);
        GtkWidget *parent = gtk_widget_get_parent(entry);
        gint top = -1;

        if (GTK_IS_GRID(parent))
            gtk_container_child_get(GTK_CONTAINER(parent), entry,
                                    "top-attach", &top, NULL);
        if (top == row)
        {
            found = entry;
            break;
        }
    }
    g_ptr_array_unref(entries);
    return found;
}

static GtkWidget *
find_button(GtkWidget *root, const gchar *label)
{
    GPtrArray *buttons = g_ptr_array_new();
    GtkWidget *found = NULL;
    guint i;

    collect_widgets(root, GTK_TYPE_BUTTON, buttons);
    for (i = 0; i < buttons->len; i++)
    {
        GtkWidget *button = g_ptr_array_index(buttons, i);
        if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(button)), label) == 0)
        {
            found = button;
            break;
        }
    }
    g_ptr_array_unref(buttons);
    return found;
}

static void
select_source(GtkWidget *manager, const gchar *id)
{
    GPtrArray *trees = g_ptr_array_new();
    GtkTreeModel *model;
    GtkTreeIter iter;
    gboolean selected = FALSE;

    collect_widgets(manager, GTK_TYPE_TREE_VIEW, trees);
    g_assert_cmpuint(trees->len, ==, 1);
    model = gtk_tree_view_get_model(GTK_TREE_VIEW(
        g_ptr_array_index(trees, 0)));
    if (gtk_tree_model_get_iter_first(model, &iter))
    {
        do
        {
            gchar *row_id = NULL;
            gtk_tree_model_get(model, &iter, 8, &row_id, -1);
            if (g_strcmp0(row_id, id) == 0)
            {
                GtkTreeSelection *selection = gtk_tree_view_get_selection(
                    GTK_TREE_VIEW(g_ptr_array_index(trees, 0)));
                gtk_tree_selection_select_iter(selection, &iter);
                selected = TRUE;
            }
            g_free(row_id);
        }
        while (!selected && gtk_tree_model_iter_next(model, &iter));
    }
    g_ptr_array_unref(trees);
    g_assert_true(selected);
}

typedef struct
{
    const gchar *title;
    const gchar *first;
    const gchar *second;
    const gchar *third;
    gdouble priority;
} EntryResponse;

static gboolean
respond_to_entry_dialog(gpointer user_data)
{
    EntryResponse *response = user_data;
    GtkWidget *dialog = find_window(response->title);
    GPtrArray *spins;
    GtkWidget *entry;

    if (dialog == NULL)
        return G_SOURCE_CONTINUE;
    spins = g_ptr_array_new();
    collect_widgets(dialog, GTK_TYPE_SPIN_BUTTON, spins);
    if (g_strcmp0(response->title, "Add Orbital Data Source") == 0)
    {
        entry = find_entry_in_row(dialog, 0);
        if (response->first != NULL)
            gtk_entry_set_text(GTK_ENTRY(entry), response->first);
        entry = find_entry_in_row(dialog, 1);
        if (response->second != NULL)
            gtk_entry_set_text(GTK_ENTRY(entry), response->second);
        entry = find_entry_in_row(dialog, 2);
        if (response->third != NULL)
            gtk_entry_set_text(GTK_ENTRY(entry), response->third);
    }
    else
    {
        entry = find_entry_in_row(dialog, 0);
        if (response->first != NULL)
            gtk_entry_set_text(GTK_ENTRY(entry), response->first);
        entry = find_entry_in_row(dialog, 1);
        if (response->second != NULL)
            gtk_entry_set_text(GTK_ENTRY(entry), response->second);
        entry = find_entry_in_row(dialog, 3);
        if (response->third != NULL)
            gtk_entry_set_text(GTK_ENTRY(entry), response->third);
    }
    if (response->priority > 0.0 && spins->len > 0)
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(g_ptr_array_index(spins, 0)),
                                  response->priority);
    g_ptr_array_unref(spins);
    gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    return G_SOURCE_REMOVE;
}

static gchar *
server_url(GtkAcceptanceState *state, const gchar *path)
{
    gchar *port = NULL;
    gchar *url;
    g_assert_true(g_file_get_contents(state->port_path, &port, NULL, NULL));
    url = g_strdup_printf("http://127.0.0.1:%s/%s", g_strstrip(port), path);
    g_free(port);
    return url;
}

static gboolean
test_add_edit_remove_and_configure_dialog(GtkAcceptanceState *state)
{
    GtkWidget *manager = find_window("Orbital Data Sources");
    GPtrArray *sources;
    OrbitalSource *source = NULL;
    gchar *url;
    guint i;

    g_assert_nonnull(manager);

    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *candidate = g_ptr_array_index(sources, i);
        if (candidate->builtin && candidate->enabled)
        {
            select_source(manager, candidate->id);
            gtk_button_clicked(GTK_BUTTON(find_button(manager,
                                                       "Enable/Disable")));
        }
    }
    g_ptr_array_unref(sources);

    url = server_url(state, "fail");
    {
        EntryResponse response = {
            "Add Orbital Data Source", "GTK acceptance provider", url,
            "json", 0
        };
        g_idle_add(respond_to_entry_dialog, &response);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Add custom")));
    }
    g_free(url);

    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *candidate = g_ptr_array_index(sources, i);
        if (g_strcmp0(candidate->name, "GTK acceptance provider") == 0)
        {
            source = candidate;
            state->source_id = g_strdup(source->id);
            break;
        }
    }
    g_assert_nonnull(source);
    g_ptr_array_unref(sources);

    url = server_url(state, "fail");
    {
        EntryResponse response = {
            "Add Orbital Data Source", "Temporary provider", url, "json", 0
        };
        g_idle_add(respond_to_entry_dialog, &response);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Add custom")));
    }
    g_free(url);
    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *candidate = g_ptr_array_index(sources, i);
        if (g_strcmp0(candidate->name, "Temporary provider") == 0)
        {
            select_source(manager, candidate->id);
            gtk_button_clicked(GTK_BUTTON(find_button(manager,
                                                       "Remove custom")));
            break;
        }
    }
    g_assert_cmpuint(i, <, sources->len);
    g_ptr_array_unref(sources);
    select_source(manager, state->source_id);

    url = server_url(state, "fail");
    {
        EntryResponse response = {
            "Edit Orbital Data Source", url, "json", "edited-group", 7
        };
        g_idle_add(respond_to_entry_dialog, &response);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Edit custom")));
    }
    g_free(url);
    select_source(manager, state->source_id);
    gtk_button_clicked(GTK_BUTTON(find_button(manager, "Enable/Disable")));
    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
        if (g_strcmp0(((OrbitalSource *) g_ptr_array_index(sources, i))->id,
                      state->source_id) == 0)
            g_assert_false(((OrbitalSource *) g_ptr_array_index(sources, i))->enabled);
    g_ptr_array_unref(sources);
    select_source(manager, state->source_id);
    gtk_button_clicked(GTK_BUTTON(find_button(manager, "Enable/Disable")));

    select_source(manager, "builtin-celestrak-active");
    {
        EntryResponse response = {
            "Edit Orbital Data Source", NULL, "json", "starlink", 3
        };
        g_idle_add(respond_to_entry_dialog, &response);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Edit custom")));
    }

    {
        GPtrArray *spins = g_ptr_array_new();
        GPtrArray *checks = g_ptr_array_new();
        collect_widgets(manager, GTK_TYPE_SPIN_BUTTON, spins);
        collect_widgets(manager, GTK_TYPE_CHECK_BUTTON, checks);
        g_assert_cmpuint(spins->len, ==, 1);
        g_assert_cmpuint(checks->len, ==, 1);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(
            g_ptr_array_index(spins, 0)), 900);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(
            g_ptr_array_index(checks, 0)), FALSE);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Save schedule")));
        g_ptr_array_unref(spins);
        g_ptr_array_unref(checks);
    }

    sources = orbital_sources_load();
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *candidate = g_ptr_array_index(sources, i);
        if (g_strcmp0(candidate->id, "builtin-celestrak-active") == 0)
        {
            g_assert_cmpstr(candidate->group, ==, "starlink");
            g_assert_cmpuint(candidate->priority, ==, 3);
        }
        if (g_strcmp0(candidate->id, state->source_id) == 0)
        {
            g_assert_true(candidate->enabled);
            g_assert_cmpuint(candidate->priority, ==, 7);
        }
    }
    g_ptr_array_unref(sources);
    g_assert_cmpuint(orbital_sources_load_auto_interval(), ==, 900);
    g_assert_false(orbital_sources_load_auto_enabled());

    gtk_dialog_response(GTK_DIALOG(manager), GTK_RESPONSE_CLOSE);
    state->finished = TRUE;
    return G_SOURCE_REMOVE;
}

static gboolean
close_reopened_dialog(gpointer user_data)
{
    GtkWidget *manager = find_window("Orbital Data Sources");
    g_assert_nonnull(manager);
    select_source(manager, ((GtkAcceptanceState *) user_data)->source_id);
    gtk_dialog_response(GTK_DIALOG(manager), GTK_RESPONSE_CLOSE);
    return G_SOURCE_REMOVE;
}

static void
test_reopen_and_verify_persistence(GtkAcceptanceState *state)
{
    GPtrArray *sources = orbital_sources_load();
    gboolean found_provider = FALSE;
    guint i;

    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *source = g_ptr_array_index(sources, i);
        if (g_strcmp0(source->id, state->source_id) == 0)
            found_provider = TRUE;
        if (g_strcmp0(source->id, "builtin-celestrak-active") == 0)
            g_assert_cmpstr(source->group, ==, "starlink");
    }
    g_assert_true(found_provider);
    g_assert_cmpuint(orbital_sources_load_auto_interval(), ==, 900);
    g_assert_false(orbital_sources_load_auto_enabled());
    g_ptr_array_unref(sources);

    g_idle_add(close_reopened_dialog, state);
    activate_orbital_sources_action();
}

static void
collect_text(GtkWidget *widget, GString *text)
{
    GList *children;
    GList *iter;
    if (GTK_IS_LABEL(widget))
    {
        g_string_append(text, gtk_label_get_text(GTK_LABEL(widget)));
        g_string_append_c(text, '\n');
    }
    if (!GTK_IS_CONTAINER(widget))
        return;
    children = gtk_container_get_children(GTK_CONTAINER(widget));
    for (iter = children; iter != NULL; iter = iter->next)
        collect_text(GTK_WIDGET(iter->data), text);
    g_list_free(children);
}

static gboolean
update_ui_actions(gpointer user_data)
{
    GtkAcceptanceState *state = user_data;
    GtkWidget *manager = find_window("Orbital Data Sources");
    GtkWidget *progress = find_window("Updating orbital data");
    GtkWidget *message = find_message_dialog();
    static gboolean selected_started;
    static gboolean all_started;
    static gboolean cancel_started;

    if (message != NULL)
    {
        GString *text = g_string_new(NULL);
        collect_text(message, text);
        if (strstr(text->str, "Sources attempted: 1") != NULL)
        {
            state->summaries++;
            if (strstr(text->str, "HTTP status") != NULL)
                state->saw_failure = TRUE;
            if (strstr(text->str, "Cancelled: Yes") != NULL)
                state->saw_cancellation = TRUE;
        }
        gtk_dialog_response(GTK_DIALOG(message), GTK_RESPONSE_OK);
        g_string_free(text, TRUE);
    }
    if (progress != NULL)
    {
        GString *text = g_string_new(NULL);
        collect_text(progress, text);
        if (strstr(text->str, "Downloading") != NULL ||
            strstr(text->str, "Parsing and merging") != NULL)
            state->saw_progress = TRUE;
        g_string_free(text, TRUE);
    }

    if (manager != NULL && !selected_started)
    {
        select_source(manager, state->source_id);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Update selected")));
        selected_started = TRUE;
        return G_SOURCE_CONTINUE;
    }
    if (state->summaries >= 1 && manager != NULL && !all_started)
    {
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Update all")));
        all_started = TRUE;
        return G_SOURCE_CONTINUE;
    }
    if (state->summaries >= 2 && manager != NULL && !cancel_started)
    {
        gchar *url = server_url(state, "slow");
        EntryResponse response = {
            "Edit Orbital Data Source", url, "json", "edited-group", 7
        };
        g_idle_add(respond_to_entry_dialog, &response);
        select_source(manager, state->source_id);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Edit custom")));
        g_free(url);
        select_source(manager, state->source_id);
        gtk_button_clicked(GTK_BUTTON(find_button(manager, "Update selected")));
        cancel_started = TRUE;
        return G_SOURCE_CONTINUE;
    }
    if (cancel_started && progress != NULL)
    {
        gtk_dialog_response(GTK_DIALOG(progress), GTK_RESPONSE_CANCEL);
        return G_SOURCE_CONTINUE;
    }
    if (state->summaries >= 3 && manager != NULL)
    {
        gtk_dialog_response(GTK_DIALOG(manager), GTK_RESPONSE_CLOSE);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
test_real_source_manager_signals(void)
{
    const gchar *script =
        "import http.server, sys, time\n"
        "class H(http.server.BaseHTTPRequestHandler):\n"
        " def do_GET(self):\n"
        "  if self.path == '/slow': time.sleep(2)\n"
        "  if self.path == '/fail': self.send_response(503); self.end_headers(); return\n"
        "  body=b'[{\"NORAD_CAT_ID\":12345}]'; self.send_response(200); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body)\n"
        " def log_message(self,*a): pass\n"
        "s=http.server.ThreadingHTTPServer(('127.0.0.1',0),H)\n"
        "open(sys.argv[1],'w').write(str(s.server_address[1])); s.serve_forever()\n";
    GtkAcceptanceState state = {0};
    gchar *server_path;
    gchar *argv[3];
    gchar *satdata;
    gchar *config;
    gchar *port = NULL;
    GError *error = NULL;
    guint attempt;

    state.directory = g_dir_make_tmp("gpredict-gtk-source-XXXXXX", &error);
    g_assert_no_error(error);
    state.port_path = g_build_filename(state.directory, "port", NULL);
    server_path = g_build_filename(state.directory, "server.py", NULL);
    g_assert_true(g_file_set_contents(server_path, script, -1, &error));
    g_assert_no_error(error);
    argv[0] = (gchar *) "python3";
    argv[1] = server_path;
    argv[2] = state.port_path;
    state.server = g_subprocess_newv((const gchar *const *) argv,
                                     G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);
    for (attempt = 0; attempt < 100; attempt++)
    {
        g_usleep(10000);
        if (g_file_get_contents(state.port_path, &port, NULL, NULL))
            break;
    }
    g_assert_nonnull(port);
    g_free(port);

    satdata = get_satdata_dir();
    config = g_build_filename(satdata, "orbital-sources.conf", NULL);
    g_remove(config);
    g_mkdir_with_parents(satdata, 0700);
    g_idle_add((GSourceFunc) test_add_edit_remove_and_configure_dialog,
               &state);
    activate_orbital_sources_action();
    g_assert_true(state.finished);

    test_reopen_and_verify_persistence(&state);
    g_idle_add(update_ui_actions, &state);
    activate_orbital_sources_action();
    g_assert_cmpuint(state.summaries, ==, 3);
    g_assert_true(state.saw_progress);
    g_assert_true(state.saw_failure);
    g_assert_true(state.saw_cancellation);

    g_subprocess_force_exit(state.server);
    g_subprocess_wait(state.server, NULL, NULL);
    g_object_unref(state.server);
    g_remove(server_path);
    g_remove(state.port_path);
    g_remove(config);
    g_rmdir(state.directory);
    g_free(state.source_id);
    g_free(server_path);
    g_free(state.port_path);
    g_free(state.directory);
    g_free(config);
    g_free(satdata);
}

static void
test_application_satellite_reload_and_propagation(void)
{
    const gchar *initial =
        "[{\"OBJECT_NAME\":\"Refresh test satellite\","
        "\"NORAD_CAT_ID\":88894,\"EPOCH\":\"2025-01-01T00:00:00Z\","
        "\"MEAN_MOTION\":15.0,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":100,"
        "\"ARG_OF_PERICENTER\":200,\"MEAN_ANOMALY\":10}]";
    const gchar *newer =
        "[{\"OBJECT_NAME\":\"Refresh test satellite\","
        "\"NORAD_CAT_ID\":88894,\"EPOCH\":\"2025-01-02T00:00:00Z\","
        "\"MEAN_MOTION\":15.5,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":120,"
        "\"ARG_OF_PERICENTER\":220,\"MEAN_ANOMALY\":30}]";
    gchar *satdata = get_satdata_dir();
    gchar *path = g_build_filename(satdata, "88894.sat", NULL);
    OmmImportSummary summary;
    GPtrArray *issues = NULL;
    sat_t *before = g_new0(sat_t, 1);
    sat_t *after = g_new0(sat_t, 1);
    qth_t qth = {0};
    gdouble before_aos;
    gdouble after_aos;
    GError *error = NULL;

    g_mkdir_with_parents(satdata, 0700);
    g_remove(path);
    g_assert_true(omm_import_orbital_data(initial, -1, OMM_FORMAT_JSON,
                                          satdata, "refresh-provider", 1,
                                          &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.added, ==, 1);
    g_ptr_array_unref(issues);

    g_assert_cmpint(gtk_sat_data_read_sat(88894, before), ==, 0);
    g_assert_cmpint(before->tle.catnr, ==, 88894);
    g_assert_cmpfloat_with_epsilon(before->tle.xno,
                                   15.0 * 2.0 * G_PI / 1440.0, 1.0e-8);
    g_assert_true(isfinite(before->pos.x));
    g_assert_true(isfinite(before->pos.y));
    g_assert_nonnull(strstr(before->nickname, "Refresh test satellite"));

    g_assert_true(omm_import_orbital_data(newer, -1, OMM_FORMAT_JSON,
                                          satdata, "refresh-provider", 1,
                                          &summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(summary.updated, ==, 1);
    g_ptr_array_unref(issues);

    g_assert_cmpint(gtk_sat_data_read_sat(88894, after), ==, 0);
    g_assert_cmpfloat_with_epsilon(after->tle.xno,
                                   15.5 * 2.0 * G_PI / 1440.0, 1.0e-8);
    g_assert_cmpfloat(after->tle.epoch_julian, >, before->tle.epoch_julian);
    g_assert_cmpfloat(after->pos.x, !=, before->pos.x);

    before_aos = find_aos(before, &qth, after->tle.epoch_julian + 0.2, 3.0);
    after_aos = find_aos(after, &qth, after->tle.epoch_julian + 0.2, 3.0);
    g_assert_cmpfloat(before_aos, >, 0.0);
    g_assert_cmpfloat(after_aos, >, 0.0);
    g_assert_cmpfloat(fabs(after_aos - before_aos), >, 1.0e-7);

    gtk_sat_data_free_sat(before);
    gtk_sat_data_free_sat(after);
    g_remove(path);
    g_free(path);
    g_free(satdata);
}

typedef struct
{
    GMainLoop *loop;
    OrbitalUpdateSummary summary;
    guint issue_count;
    gboolean completed;
} ModuleUpdateState;

static void
module_update_done(OrbitalUpdateSummary *summary,
                   GPtrArray *issues,
                   gpointer user_data)
{
    ModuleUpdateState *state = user_data;

    state->summary = *summary;
    state->issue_count = issues != NULL ? issues->len : 0;
    state->completed = TRUE;
    g_main_loop_quit(state->loop);
}

static void
test_production_module_manager_refresh(void)
{
    gint catnum = 88895;
    const gchar *initial =
        "[{\"OBJECT_NAME\":\"Module refresh satellite\","
        "\"NORAD_CAT_ID\":88895,\"EPOCH\":\"2025-01-01T00:00:00Z\","
        "\"MEAN_MOTION\":15.0,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":100,"
        "\"ARG_OF_PERICENTER\":200,\"MEAN_ANOMALY\":10}]";
    const gchar *updated =
        "[{\"OBJECT_NAME\":\"Module refresh satellite\","
        "\"NORAD_CAT_ID\":88895,\"EPOCH\":\"2025-01-02T00:00:00Z\","
        "\"MEAN_MOTION\":15.5,\"ECCENTRICITY\":0.001,"
        "\"INCLINATION\":45,\"RA_OF_ASC_NODE\":120,"
        "\"ARG_OF_PERICENTER\":220,\"MEAN_ANOMALY\":30}]";
    const gchar *server_script =
        "import http.server,sys\n"
        "body=open(sys.argv[1],'rb').read()\n"
        "class H(http.server.BaseHTTPRequestHandler):\n"
        " def do_GET(self):\n"
        "  self.send_response(200); self.send_header('Content-Type','application/json'); self.send_header('Content-Length',str(len(body))); self.end_headers(); self.wfile.write(body)\n"
        " def log_message(self,*a): pass\n"
        "s=http.server.ThreadingHTTPServer(('127.0.0.1',0),H)\n"
        "open(sys.argv[2],'w').write(str(s.server_address[1])); s.serve_forever()\n";
    GError *error = NULL;
    gchar *directory = g_dir_make_tmp("gpredict-module-refresh-XXXXXX",
                                      &error);
    gchar *satdata = get_satdata_dir();
    gchar *modules_dir = get_modules_dir();
    gchar *satfile = g_strdup_printf("%s%c%d.sat", satdata,
                                     G_DIR_SEPARATOR, catnum);
    gchar *module_path = g_build_filename(modules_dir,
                                          "AcceptanceRefresh.mod", NULL);
    gchar *server_script_path = NULL;
    gchar *body_path = NULL;
    gchar *port_path = NULL;
    gchar *port = NULL;
    gchar *url = NULL;
    gchar *sources_path = g_build_filename(satdata,
                                           "orbital-sources.conf", NULL);
    gchar *source_id = g_strdup("module-refresh-provider");
    gchar *source_name = g_strdup("Module refresh provider");
    gchar *source_format = g_strdup("json");
    GSubprocess *server = NULL;
    gchar *server_argv[5];
    GKeyFile *module_cfg = NULL;
    GPtrArray *sources = NULL;
    OrbitalSource *source = NULL;
    OmmImportSummary import_summary;
    GPtrArray *issues = NULL;
    GtkWidget *manager = NULL;
    GtkWidget *module_widget = NULL;
    GtkSatModule *module;
    GtkWidget *list_view;
    GtkWidget *single_view;
    sat_t *loaded;
    gdouble old_epoch;
    gdouble old_xno;
    gdouble old_aos;
    gdouble new_aos;
    gdouble prediction_start;
    sat_t old_prediction;
    sat_t new_prediction;
    gint old_target;
    ModuleUpdateState update = {0};
    GMainLoop *loop = NULL;
    GtkTreeSelection *selection;
    GtkTreeModel *selected_model = NULL;
    GtkTreeIter selected_iter;
    gint selected_catnum = -1;
    guint sat_key = (guint) catnum;
    guint attempt;

    g_assert_no_error(error);
    g_assert_nonnull(directory);
    g_mkdir_with_parents(satdata, 0700);
    g_mkdir_with_parents(modules_dir, 0700);
    g_assert_true(g_file_set_contents(server_script_path =
                                     g_build_filename(directory, "server.py",
                                                      NULL),
                                     server_script, -1, &error));
    g_assert_no_error(error);
    body_path = g_build_filename(directory, "response.json", NULL);
    port_path = g_build_filename(directory, "port", NULL);
    g_assert_true(g_file_set_contents(body_path, updated, -1, &error));
    g_assert_no_error(error);
    server_argv[0] = (gchar *) "python3";
    server_argv[1] = server_script_path;
    server_argv[2] = body_path;
    server_argv[3] = port_path;
    server_argv[4] = NULL;
    server = g_subprocess_newv((const gchar *const *) server_argv,
                               G_SUBPROCESS_FLAGS_NONE, &error);
    g_assert_no_error(error);
    for (attempt = 0; attempt < 100; attempt++)
    {
        g_usleep(10000);
        if (g_file_get_contents(port_path, &port, NULL, NULL))
            break;
    }
    g_assert_nonnull(port);
    url = g_strdup_printf("http://127.0.0.1:%s/omm", g_strstrip(port));

    g_remove(satfile);
    g_assert_true(omm_import_orbital_data(initial, -1, OMM_FORMAT_JSON,
                                          satdata, "module-refresh-seed", 1,
                                          &import_summary, &issues, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(import_summary.added, ==, 1);
    g_clear_pointer(&issues, g_ptr_array_unref);

    module_cfg = g_key_file_new();
    g_key_file_set_integer(module_cfg, MOD_CFG_GLOBAL_SECTION,
                           MOD_CFG_TIMEOUT_KEY, 1000);
    g_key_file_set_string(module_cfg, MOD_CFG_GLOBAL_SECTION, MOD_CFG_GRID,
                          "0;0;1;0;1;3;0;1;1;2");
    g_key_file_set_integer_list(module_cfg, MOD_CFG_GLOBAL_SECTION,
                                MOD_CFG_SATS_KEY, &catnum, 1);
    g_assert_true(g_key_file_save_to_file(module_cfg, module_path, &error));
    g_assert_no_error(error);
    g_key_file_unref(module_cfg);
    module_cfg = NULL;

    app = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    manager = mod_mgr_create();
    gtk_container_add(GTK_CONTAINER(app), manager);
    module_widget = gtk_sat_module_new(module_path);
    g_assert_true(IS_GTK_SAT_MODULE(module_widget));
    module = GTK_SAT_MODULE(module_widget);
    module->state = GTK_SAT_MOD_STATE_WINDOW;
    g_assert_cmpint(mod_mgr_add_module(module_widget, FALSE), ==, 0);
    g_assert_cmpuint(g_hash_table_size(module->satellites), ==, 1);
    gtk_sat_module_select_sat(module, catnum);
    module->event_count = 9;
    old_target = module->target;
    loaded = g_hash_table_lookup(module->satellites, &sat_key);
    g_assert_nonnull(loaded);
    old_epoch = loaded->tle.epoch_julian;
    old_xno = loaded->tle.xno;
    old_prediction = *loaded;
    prediction_start = loaded->tle.epoch_julian + 0.3;
    old_aos = find_aos(&old_prediction, module->qth, prediction_start, 3.0);
    g_assert_cmpfloat(old_aos, >, 0.0);

    g_assert_cmpuint(module->nviews, ==, 2);
    list_view = GTK_WIDGET(g_slist_nth_data(module->views, 0));
    single_view = GTK_WIDGET(g_slist_nth_data(module->views, 1));
    g_assert_true(IS_GTK_SAT_LIST(list_view));
    g_assert_true(IS_GTK_SINGLE_SAT(single_view));
    g_assert_true(GTK_SAT_LIST(list_view)->satellites == module->satellites);
    g_assert_true(GTK_SINGLE_SAT(single_view)->sats != NULL);

    sources = orbital_sources_load();
    for (attempt = 0; attempt < sources->len; attempt++)
        ((OrbitalSource *) g_ptr_array_index(sources, attempt))->enabled = FALSE;
    source = g_new0(OrbitalSource, 1);
    source->id = g_strdup(source_id);
    source->name = g_strdup(source_name);
    source->url = g_strdup(url);
    source->format = g_strdup(source_format);
    source->priority = 1;
    source->enabled = TRUE;
    g_ptr_array_add(sources, source);
    g_assert_true(orbital_sources_save(sources, &error));
    g_assert_no_error(error);
    g_ptr_array_unref(sources);
    sources = NULL;

    orbital_source_scheduler_set_refresh_callback(mod_mgr_reload_sats);
    loop = g_main_loop_new(NULL, FALSE);
    update.loop = loop;
    orbital_source_scheduler_update_now_async(NULL, NULL, module_update_done,
                                              &update);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);
    loop = NULL;
    orbital_source_scheduler_set_refresh_callback(NULL);

    g_assert_true(update.completed);
    g_assert_cmpuint(update.summary.sources_successful, ==, 1);
    g_assert_cmpuint(update.summary.sources_failed, ==, 0);
    g_assert_cmpuint(update.summary.records_updated, ==, 1);
    g_assert_cmpuint(update.issue_count, ==, 0);
    g_assert_cmpuint(module->event_count, ==, 0);
    g_assert_cmpint(module->target, ==, old_target);
    g_assert_cmpuint(g_hash_table_size(module->satellites), ==, 1);
    loaded = g_hash_table_lookup(module->satellites, &sat_key);
    g_assert_nonnull(loaded);
    g_assert_cmpfloat(loaded->tle.epoch_julian, >, old_epoch);
    g_assert_cmpfloat(loaded->tle.xno, !=, old_xno);
    g_assert_true(GTK_SAT_LIST(list_view)->satellites == module->satellites);
    g_assert_true(g_slist_find(GTK_SINGLE_SAT(single_view)->sats,
                              loaded) != NULL);
    g_assert_cmpint(gtk_sat_data_read_sat(catnum, &new_prediction), ==, 0);
    new_aos = find_aos(&new_prediction, module->qth, prediction_start, 3.0);
    g_assert_cmpfloat(new_aos, >, 0.0);
    g_assert_cmpfloat(fabs(new_aos - old_aos), >, 1.0e-7);

    selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(
        GTK_SAT_LIST(list_view)->treeview));
    g_assert_true(gtk_tree_selection_get_selected(selection, &selected_model,
                                                   &selected_iter));
    gtk_tree_model_get(selected_model, &selected_iter, SAT_LIST_COL_CATNUM,
                       &selected_catnum, -1);
    g_assert_cmpint(selected_catnum, ==, catnum);
    g_assert_cmpint(module->target, ==, catnum);
    g_assert_cmpuint(module->event_count, ==, 0);

    g_subprocess_force_exit(server);
    g_subprocess_wait(server, NULL, NULL);
    g_object_unref(server);
    mod_mgr_remove_module(module_widget);
    gtk_widget_destroy(module_widget);
    gtk_widget_destroy(app);
    app = NULL;
    g_remove(satfile);
    g_remove(module_path);
    g_remove(sources_path);
    g_remove(server_script_path);
    g_remove(body_path);
    g_remove(port_path);
    g_rmdir(directory);
    g_free(port);
    g_free(url);
    g_free(source_id);
    g_free(source_name);
    g_free(source_format);
    g_free(server_script_path);
    g_free(body_path);
    g_free(port_path);
    g_free(sources_path);
    g_free(module_path);
    g_free(satfile);
    g_free(modules_dir);
    g_free(satdata);
    g_free(directory);
}

int
main(int argc, char **argv)
{
    gchar *config = g_dir_make_tmp("gpredict-gtk-config-XXXXXX", NULL);
    g_assert_nonnull(config);
    g_setenv("XDG_CONFIG_HOME", config, TRUE);
    sat_cfg_load();
    g_test_init(&argc, &argv, NULL);
    if (!gtk_init_check(&argc, &argv))
    {
        g_test_message("No graphical display available for GTK signal tests");
        return 77;
    }
    g_test_add_func("/gtk/orbital-source-manager/signals",
                    test_real_source_manager_signals);
    g_test_add_func("/gtk/application/satellite-reload-propagation",
                    test_application_satellite_reload_and_propagation);
    g_test_add_func("/gtk/application/production-module-manager-refresh",
                    test_production_module_manager_refresh);
    {
        gint result = g_test_run();
        gchar *user_config = g_build_filename(config, "Gpredict", NULL);
        gchar *satdata = g_build_filename(user_config, "satdata", NULL);
        gchar *sources = g_build_filename(satdata, "orbital-sources.conf",
                                          NULL);

        sat_cfg_close();
        g_remove(sources);
        g_rmdir(satdata);
        g_rmdir(user_config);
        g_rmdir(config);
        g_free(sources);
        g_free(satdata);
        g_free(user_config);
        g_free(config);
        return result;
    }
}
