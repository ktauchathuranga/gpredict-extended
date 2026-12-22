/*
  Gpredict: Real-time satellite tracking and orbit prediction program

  Copyright (C)  2001-2017  Alexandru Csete, OZ9AEC.
 
  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation; either version 2 of the License, or
  (at your option) any later version.
  
  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.
  
  You should have received a copy of the GNU General Public License
  along with this program; if not, visit http://www.fsf.org/
*/
#ifdef HAVE_CONFIG_H
#include <build-config.h>
#endif

#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include "about.h"
#include "compat.h"
#include "config-keys.h"
#include "gpredict-help.h"
#include "gpredict-utils.h"
#include "gtk-sat-module.h"
#include "gtk-sat-module-popup.h"
#include "menubar.h"
#include "mod-cfg.h"
#include "mod-mgr.h"
#include "omm-import.h"
#include "sat-cfg.h"
#include "sat-log.h"
#include "sat-log-browser.h"
#include "sat-pref.h"
#include "tle-update.h"
#include "trsp-update.h"
#include "orbital-source.h"
#include "orbital-source-scheduler.h"


extern GtkWidget *app;

typedef struct
{
    gchar *csv_path;
    gchar *satdata_directory;
    GtkWidget *progress_dialog;
    GCancellable *cancellable;
    gboolean operation_active;
} OmmImportTaskData;

typedef struct
{
    OmmImportSummary summary;
    GPtrArray *issues;
} OmmImportTaskResult;

typedef struct
{
    GPtrArray *sources;
    GtkListStore *store;
    GtkTreeView *tree;
} OrbitalSourceDialogContext;

typedef struct
{
    GWeakRef window;
    GWeakRef dialog;
    GWeakRef label;
    GWeakRef progress;
    GCancellable *cancellable;
} OrbitalUpdateDialogContext;

static void
omm_import_task_data_free(gpointer user_data)
{
    OmmImportTaskData *data = user_data;

    g_free(data->csv_path);
    g_free(data->satdata_directory);
    g_clear_object(&data->progress_dialog);
    g_clear_object(&data->cancellable);
    g_free(data);
}

static void
omm_import_task_result_free(gpointer user_data)
{
    OmmImportTaskResult *result = user_data;

    if (result == NULL)
        return;
    if (result->issues != NULL)
        g_ptr_array_unref(result->issues);
    g_free(result);
}

static void
omm_import_worker(GTask *task, gpointer source_object,
                  gpointer task_data, GCancellable *cancellable)
{
    OmmImportTaskData *data = task_data;
    OmmImportTaskResult *result = g_new0(OmmImportTaskResult, 1);
    GError *error = NULL;

    (void)source_object;

    if (cancellable != NULL &&
        g_cancellable_set_error_if_cancelled(cancellable, &error))
    {
        g_free(result);
        g_task_return_error(task, error);
        return;
    }

    if (!omm_import_celestrak_csv_file_cancellable(
            data->csv_path, data->satdata_directory, cancellable,
            &result->summary, &result->issues, &error))
    {
        g_free(result);
        g_task_return_error(task, error);
        return;
    }

    g_task_return_pointer(task, result, omm_import_task_result_free);
}

static void
omm_import_done(GObject *source_object, GAsyncResult *async_result,
                gpointer user_data)
{
    GTask *task = G_TASK(async_result);
    OmmImportTaskData *task_data = g_task_get_task_data(task);
    OmmImportTaskResult *result;
    GError *error = NULL;
    GtkWidget *message;
    GString *text;
    guint i;
    guint displayed_issues = 0;

    (void)source_object;
    (void)user_data;

    result = g_task_propagate_pointer(task, &error);
    if (task_data->operation_active)
    {
        task_data->operation_active = FALSE;
        orbital_source_scheduler_end_external_operation();
    }

    if (orbital_source_scheduler_is_shutting_down() || app == NULL)
    {
        g_clear_error(&error);
        omm_import_task_result_free(result);
        return;
    }

    if (task_data->progress_dialog != NULL)
        gtk_widget_destroy(task_data->progress_dialog);

    if (error != NULL)
    {
        message = gtk_message_dialog_new(GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         GTK_MESSAGE_ERROR,
                                         GTK_BUTTONS_OK,
                                         _("OMM CSV import failed: %s"),
                                         error->message);
        g_clear_error(&error);
    }
    else
    {
        if (result->summary.added + result->summary.updated > 0)
            mod_mgr_reload_sats();

        text = g_string_new(NULL);
        g_string_append_printf(text,
                               _("Records parsed: %u\n"
                                 "New satellites: %u\n"
                                 "Updated satellites: %u\n"
                                 "Unchanged satellites: %u\n"
                                 "Invalid records: %u\n"
                                 "Duplicates: %u\n"
                                 "File errors: %u"),
                               result->summary.records,
                               result->summary.added,
                               result->summary.updated,
                               result->summary.unchanged,
                               result->summary.invalid,
                               result->summary.duplicates,
                               result->summary.failed);
        for (i = 0; i < result->issues->len && displayed_issues < 10; i++)
        {
            g_string_append_printf(text, "\n\n%s",
                                   (gchar *) g_ptr_array_index(result->issues, i));
            displayed_issues++;
        }
        if (result->issues->len > displayed_issues)
            g_string_append_printf(text, _("\n\n... and %u more issue(s)."),
                                   result->issues->len - displayed_issues);

        message = gtk_message_dialog_new(GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         GTK_MESSAGE_INFO,
                                         GTK_BUTTONS_OK, "%s", text->str);
        g_string_free(text, TRUE);
    }

    gtk_dialog_run(GTK_DIALOG(message));
    gtk_widget_destroy(message);
    omm_import_task_result_free(result);
}

/* Create new module */
static void menubar_new_mod_cb(GtkWidget * widget, gpointer data)
{
    gchar          *modnam = NULL;
    gchar          *modfile;
    gchar          *confdir;
    GtkWidget      *module = NULL;

    (void)widget;
    (void)data;

    sat_log_log(SAT_LOG_LEVEL_DEBUG,
                _("%s: Starting new module configurator..."), __func__);

    modnam = mod_cfg_new();

    if (modnam)
    {
        sat_log_log(SAT_LOG_LEVEL_DEBUG, _("%s: New module name is %s."),
                    __func__, modnam);

        confdir = get_modules_dir();
        modfile =
            g_strconcat(confdir, G_DIR_SEPARATOR_S, modnam, ".mod", NULL);
        g_free(confdir);

        /* create new module */
        module = gtk_sat_module_new(modfile);

        if (module == NULL)
        {
            GtkWidget      *dialog;

            dialog = gtk_message_dialog_new(GTK_WINDOW(app),
                                            GTK_DIALOG_MODAL |
                                            GTK_DIALOG_DESTROY_WITH_PARENT,
                                            GTK_MESSAGE_ERROR,
                                            GTK_BUTTONS_OK,
                                            _("Could not open %s. "
                                              "Please examine the log messages "
                                              "for details."), modnam);

            gtk_dialog_run(GTK_DIALOG(dialog));
            gtk_widget_destroy(dialog);
        }
        else
        {
            mod_mgr_add_module(module, TRUE);
        }

        g_free(modnam);
        g_free(modfile);
    }
    else
    {
        sat_log_log(SAT_LOG_LEVEL_DEBUG, _("%s: New module config cancelled."),
                    __func__);
    }
}

/*
 * Create a module window.
 *
 * This function is used to create a module window when opening modules
 * that should not be packed into the notebook.
 */
static void create_module_window(GtkWidget * module)
{
    gint            w, h;
    gchar          *icon;       /* icon file name */
    gchar          *title;      /* window title */
    GtkAllocation   aloc;

    gtk_widget_get_allocation(module, &aloc);
    /* get stored size; use size from main window if size not explicitly stoed */
    if (g_key_file_has_key(GTK_SAT_MODULE(module)->cfgdata,
                           MOD_CFG_GLOBAL_SECTION, MOD_CFG_WIN_WIDTH, NULL))
    {
        w = g_key_file_get_integer(GTK_SAT_MODULE(module)->cfgdata,
                                   MOD_CFG_GLOBAL_SECTION, MOD_CFG_WIN_WIDTH,
                                   NULL);
    }
    else
    {
        w = aloc.width;
    }
    if (g_key_file_has_key(GTK_SAT_MODULE(module)->cfgdata,
                           MOD_CFG_GLOBAL_SECTION, MOD_CFG_WIN_HEIGHT, NULL))
    {
        h = g_key_file_get_integer(GTK_SAT_MODULE(module)->cfgdata,
                                   MOD_CFG_GLOBAL_SECTION, MOD_CFG_WIN_HEIGHT,
                                   NULL);
    }
    else
    {
        h = aloc.height;
    }

    /* create window */
    GTK_SAT_MODULE(module)->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    title = g_strconcat(_("GPREDICT: "),
                        GTK_SAT_MODULE(module)->name,
                        " (", GTK_SAT_MODULE(module)->qth->name, ")", NULL);
    gtk_window_set_title(GTK_WINDOW(GTK_SAT_MODULE(module)->win), title);
    g_free(title);
    gtk_window_set_default_size(GTK_WINDOW(GTK_SAT_MODULE(module)->win), w, h);
    g_signal_connect(G_OBJECT(GTK_SAT_MODULE(module)->win), "configure_event",
                     G_CALLBACK(module_window_config_cb), module);

    /* window icon */
    icon = icon_file_name("gpredict-icon.png");
    if (g_file_test(icon, G_FILE_TEST_EXISTS))
    {
        gtk_window_set_icon_from_file(GTK_WINDOW(GTK_SAT_MODULE(module)->win),
                                      icon, NULL);
    }
    g_free(icon);

    /* move window to stored position if requested by configuration */
    if (sat_cfg_get_bool(SAT_CFG_BOOL_MOD_WIN_POS) &&
        g_key_file_has_key(GTK_SAT_MODULE(module)->cfgdata,
                           MOD_CFG_GLOBAL_SECTION,
                           MOD_CFG_WIN_POS_X,
                           NULL) &&
        g_key_file_has_key(GTK_SAT_MODULE(module)->cfgdata,
                           MOD_CFG_GLOBAL_SECTION, MOD_CFG_WIN_POS_Y, NULL))
    {

        gtk_window_move(GTK_WINDOW(GTK_SAT_MODULE(module)->win),
                        g_key_file_get_integer(GTK_SAT_MODULE(module)->cfgdata,
                                               MOD_CFG_GLOBAL_SECTION,
                                               MOD_CFG_WIN_POS_X, NULL),
                        g_key_file_get_integer(GTK_SAT_MODULE(module)->cfgdata,
                                               MOD_CFG_GLOBAL_SECTION,
                                               MOD_CFG_WIN_POS_Y, NULL));

    }

    /* add module to window */
    gtk_container_add(GTK_CONTAINER(GTK_SAT_MODULE(module)->win), module);

    /* show window */
    gtk_widget_show_all(GTK_SAT_MODULE(module)->win);

    /* reparent time manager window if visible */
    if (GTK_SAT_MODULE(module)->tmgActive)
    {
        gtk_window_set_transient_for(GTK_WINDOW
                                     (GTK_SAT_MODULE(module)->tmgWin),
                                     GTK_WINDOW(GTK_SAT_MODULE(module)->win));
    }
}

/*
 * Manage row activated (double click) event in the module selector window.
 * 
 * This event handler is triggered when the user double clicks on a row in the
 * "Open module" dialog window. This function will simply emit GTK_RESPONSE_OK
 * which will be interpreted as if th euser clicked on the OK button.
 */
static void select_module_row_activated_cb(GtkTreeView * tree_view,
                                           GtkTreePath * path,
                                           GtkTreeViewColumn * column,
                                           gpointer data)
{
    GtkDialog      *dialog = GTK_DIALOG(data);

    (void)tree_view;
    (void)path;
    (void)column;

    gtk_dialog_response(dialog, GTK_RESPONSE_OK);
}

static gint compare_func(GtkTreeModel * model, GtkTreeIter * a,
                         GtkTreeIter * b, gpointer userdata)
{
    gchar          *sat1, *sat2;
    gint            ret = 0;

    (void)userdata;             /* avoid unused parameter compiler warning */

    gtk_tree_model_get(model, a, 0, &sat1, -1);
    gtk_tree_model_get(model, b, 0, &sat2, -1);

    ret = gpredict_strcmp(sat1, sat2);

    g_free(sat1);
    g_free(sat2);

    return ret;
}

static gchar   *select_module()
{
    GtkWidget      *dialog;     /* the dialog window */
    GtkWidget      *modlist;    /* the treeview widget */
    GtkListStore   *liststore;  /* the list store data structure */
    GtkCellRenderer *renderer;
    GtkTreeViewColumn *column;
    GtkTreeIter     item;       /* new item added to the list store */
    GtkTreeSelection *selection;
    GtkTreeModel   *selmod;
    GtkTreeModel   *listtreemodel;
    GtkWidget      *swin;
    GDir           *dir = NULL; /* directory handle */
    GError         *error = NULL;       /* error flag and info */
    gchar          *dirname;    /* directory name */
    const gchar    *filename;   /* file name */
    gchar         **buffv;
    guint           count = 0;

    /* create and fill data model */
    liststore = gtk_list_store_new(1, G_TYPE_STRING);

    /* scan for .mod files in the user config directory and
       add the contents of each .mod file to the list store
     */
    dirname = get_modules_dir();
    dir = g_dir_open(dirname, 0, &error);

    if (dir)
    {
        sat_log_log(SAT_LOG_LEVEL_DEBUG,
                    _("%s:%s: Scanning directory %s for modules."),
                    __FILE__, __func__, dirname);

        while ((filename = g_dir_read_name(dir)))
        {
            if (g_str_has_suffix(filename, ".mod"))
            {
                /* strip extension and add to list */
                buffv = g_strsplit(filename, ".mod", 0);

                gtk_list_store_append(liststore, &item);
                gtk_list_store_set(liststore, &item, 0, buffv[0], -1);

                g_strfreev(buffv);

                count++;
            }
        }
    }
    else
    {
        sat_log_log(SAT_LOG_LEVEL_ERROR,
                    _("%s:%d: Failed to open module dir %s (%s)"),
                    __FILE__, __LINE__, dirname, error->message);
        g_clear_error(&error);
    }

    g_free(dirname);
    g_dir_close(dir);

    if (count < 1)
    {
        /* tell user that there are no modules, try "New" instead */
        dialog = gtk_message_dialog_new(GTK_WINDOW(app),
                                        GTK_DIALOG_MODAL |
                                        GTK_DIALOG_DESTROY_WITH_PARENT,
                                        GTK_MESSAGE_INFO,
                                        GTK_BUTTONS_OK,
                                        _("You do not have any modules "
                                          "set up yet. Please use File->New "
                                          "in order to create a module."));

        gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);

        return NULL;
    }

    /* create tree view */
    modlist = gtk_tree_view_new();
    listtreemodel = GTK_TREE_MODEL(liststore);
    gtk_tree_view_set_model(GTK_TREE_VIEW(modlist), listtreemodel);
    g_object_unref(liststore);
    /* connecting row activated signal postponed so that we can attach dialog window */

    swin = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(swin),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    /* sort the tree by name */
    gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(listtreemodel), 0,
                                    compare_func, NULL, NULL);
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(listtreemodel),
                                         0, GTK_SORT_ASCENDING);

    renderer = gtk_cell_renderer_text_new();
    column = gtk_tree_view_column_new_with_attributes(_("Module"), renderer,
                                                      "text", 0, NULL);
    gtk_tree_view_insert_column(GTK_TREE_VIEW(modlist), column, -1);
    gtk_widget_show(modlist);

    /* create dialog */
    dialog = gtk_dialog_new_with_buttons(_("Select a module"),
                                         GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         "_Cancel", GTK_RESPONSE_CANCEL,
                                         "_OK", GTK_RESPONSE_OK, NULL);

    gtk_window_set_default_size(GTK_WINDOW(dialog), -1, 200);
    gtk_container_add(GTK_CONTAINER(swin), modlist);
    gtk_widget_show(swin);
    gtk_box_pack_start(GTK_BOX
                       (gtk_dialog_get_content_area(GTK_DIALOG(dialog))), swin,
                       TRUE, TRUE, 0);

    /* double clicking in list will open clicked module */
    g_signal_connect(modlist, "row-activated",
                     G_CALLBACK(select_module_row_activated_cb), dialog);

    switch (gtk_dialog_run(GTK_DIALOG(dialog)))
    {
        /* user pressed OK */
    case GTK_RESPONSE_OK:
        selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(modlist));

        if (gtk_tree_selection_get_selected(selection, &selmod, &item))
        {
            gtk_tree_model_get(selmod, &item, 0, &dirname, -1);
            sat_log_log(SAT_LOG_LEVEL_DEBUG,
                        _("%s:%s: Selected module is: %s"),
                        __FILE__, __func__, dirname);
        }
        else
        {
            sat_log_log(SAT_LOG_LEVEL_ERROR,
                        _("%s:%s: No selection is list of modules."),
                        __FILE__, __func__);
            dirname = NULL;
        }
        break;

        /* everything else is regarded as CANCEL */
    default:
        dirname = NULL;
        break;
    }

    gtk_widget_destroy(dialog);

    return dirname;
}

static void menubar_open_mod_cb(GtkWidget * widget, gpointer data)
{
    gchar          *modnam = NULL;
    gchar          *modfile;
    gchar          *confdir;
    GtkWidget      *module = NULL;

    (void)widget;
    (void)data;

    sat_log_log(SAT_LOG_LEVEL_DEBUG, _("%s: Open existing module..."),
                __func__);

    modnam = select_module();

    if (modnam)
    {
        sat_log_log(SAT_LOG_LEVEL_DEBUG, _("%s: Open module %s."), __func__,
                    modnam);

        /* if the module is already open, bring it to the front instead of
           opening a second copy that shares the same .mod file */
        module = mod_mgr_get_module(modnam);
        if (module != NULL)
        {
            sat_log_log(SAT_LOG_LEVEL_INFO,
                        _("%s: Module %s is already open."), __func__,
                        modnam);
            mod_mgr_raise_module(module);
            g_free(modnam);
            return;
        }

        confdir = get_modules_dir();
        modfile =
            g_strconcat(confdir, G_DIR_SEPARATOR_S, modnam, ".mod", NULL);
        g_free(confdir);

        /* create new module */
        module = gtk_sat_module_new(modfile);

        if (module == NULL)
        {
            /* mod manager could not create the module */
            GtkWidget      *dialog;

            dialog = gtk_message_dialog_new(GTK_WINDOW(app),
                                            GTK_DIALOG_MODAL |
                                            GTK_DIALOG_DESTROY_WITH_PARENT,
                                            GTK_MESSAGE_ERROR,
                                            GTK_BUTTONS_OK,
                                            _("Could not open %s. "
                                              "Please examine the log "
                                              "messages for details."),
                                            modnam);

            gtk_dialog_run(GTK_DIALOG(dialog));
            gtk_widget_destroy(dialog);
        }
        else
        {
            /* if module state was window or user does not want to restore the
               state of the modules, pack the module into the notebook */
            if ((GTK_SAT_MODULE(module)->state == GTK_SAT_MOD_STATE_DOCKED) ||
                !sat_cfg_get_bool(SAT_CFG_BOOL_MOD_STATE))
            {
                mod_mgr_add_module(module, TRUE);
            }
            else
            {
                mod_mgr_add_module(module, FALSE);
                create_module_window(module);
            }
        }

        g_free(modnam);
        g_free(modfile);
    }
    else
    {
        sat_log_log(SAT_LOG_LEVEL_DEBUG, _("%s: Open module cancelled."),
                    __func__);
    }
}

static void menubar_message_log(GtkWidget * widget, gpointer data)
{
    (void)widget;
    (void)data;

    sat_log_browser_open();
}

static void menubar_app_exit_cb(GtkWidget * widget, gpointer data)
{
    (void)widget;
    (void)data;

    gtk_widget_destroy(app);
}

static void menubar_pref_cb(GtkWidget * widget, gpointer data)
{
    (void)widget;
    (void)data;

    sat_pref_run();
}

/* Update Frequency information from Network */
static void menubar_trsp_net_cb(GtkWidget * widget, gpointer data)
{

    GtkWidget      *dialog;
    GtkWidget      *label;
    GtkWidget      *progress;
    GtkWidget      *label1, *label2;
    GtkWidget      *box;

    (void)widget;
    (void)data;

    /* create new dialog with progress indicator */
    dialog = gtk_dialog_new_with_buttons(_("Transponder Update"),
                                         GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         "_Close", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT,
                                      FALSE);
    /* create a vbox */
    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_set_homogeneous(GTK_BOX(box), FALSE);
    gtk_container_set_border_width(GTK_CONTAINER(box), 20);

    /* add static label */
    label = gtk_label_new(NULL);
    g_object_set(label, "xalign", 0.5, "yalign", 0.5, NULL);
    gtk_label_set_markup(GTK_LABEL(label),
                         _("<b>Updating transponder files from network</b>"));
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);

    /* activity label */
    label1 = gtk_label_new("...");
    g_object_set(label1, "xalign", 0.5, "yalign", 0.5, NULL);
    gtk_box_pack_start(GTK_BOX(box), label1, FALSE, FALSE, 0);

    /* add progress bar */
    progress = gtk_progress_bar_new();
    gtk_box_pack_start(GTK_BOX(box), progress, FALSE, FALSE, 10);

    /* statistics */
    label2 = gtk_label_new(_("\n"));
    gtk_box_pack_start(GTK_BOX(box), label2, TRUE, TRUE, 0);

    /* finalise dialog */
    gtk_container_add(GTK_CONTAINER
                      (gtk_dialog_get_content_area(GTK_DIALOG(dialog))), box);
    g_signal_connect_swapped(dialog, "response",
                             G_CALLBACK(gtk_widget_destroy), dialog);

    gtk_widget_show_all(dialog);

    /* Force the drawing queue to be processed otherwise the dialog
       may not appear before we enter the TRSP updating func
       - see Gtk+ FAQ http://www.gtk.org/faq/#AEN602
     */
    while (g_main_context_iteration(NULL, FALSE));

    /* update TRSP */
    trsp_update_from_network(FALSE, progress, label1, label2);

    /* set progress bar to 100% */
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), 1.0);

    gtk_label_set_text(GTK_LABEL(label1), _("Finished"));

    /* enable close button */
    gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT,
                                      TRUE);

    /* reload satellites */
    mod_mgr_reload_sats();
}

/* Update TLE from network */
static void menubar_tle_net_cb(GtkWidget * widget, gpointer data)
{
    GtkWidget      *dialog;
    GtkWidget      *label;
    GtkWidget      *progress;
    GtkWidget      *label1, *label2;
    GtkWidget      *box;

    (void)widget;
    (void)data;

    /* create new dialog with progress indicator */
    dialog = gtk_dialog_new_with_buttons(_("TLE Update"),
                                         GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         "_Close", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT,
                                      FALSE);

    /* create a vbox */
    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_set_homogeneous(GTK_BOX(box), FALSE);
    gtk_container_set_border_width(GTK_CONTAINER(box), 20);

    /* add static label */
    label = gtk_label_new(NULL);
    g_object_set(label, "xalign", 0.5, "yalign", 0.5, NULL);
    gtk_label_set_markup(GTK_LABEL(label),
                         _("<b>Updating TLE files from network</b>"));
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);

    /* activity label */
    label1 = gtk_label_new("...");
    g_object_set(label1, "xalign", 0.5, "yalign", 0.5, NULL);
    gtk_box_pack_start(GTK_BOX(box), label1, FALSE, FALSE, 0);

    /* add progress bar */
    progress = gtk_progress_bar_new();
    gtk_box_pack_start(GTK_BOX(box), progress, FALSE, FALSE, 10);

    /* statistics */
    label2 = gtk_label_new(_("Satellites updated:\t 0\n"
                             "Satellites skipped:\t 0\n"
                             "Missing Satellites:\t 0\n"));
    gtk_box_pack_start(GTK_BOX(box), label2, TRUE, TRUE, 0);

    /* finalise dialog */
    gtk_container_add(GTK_CONTAINER
                      (gtk_dialog_get_content_area(GTK_DIALOG(dialog))), box);
    g_signal_connect_swapped(dialog, "response",
                             G_CALLBACK(gtk_widget_destroy), dialog);

    gtk_widget_show_all(dialog);

    /* Force the drawing queue to be processed otherwise the dialog
       may not appear before we enter the TLE updating func
       - see Gtk+ FAQ http://www.gtk.org/faq/#AEN602
     */
    while (g_main_context_iteration(NULL, FALSE));

    /* update TLE */
    tle_update_from_network(FALSE, progress, label1, label2);

    /* set progress bar to 100% */
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), 1.0);

    gtk_label_set_text(GTK_LABEL(label1), _("Finished"));

    /* enable close button */
    gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT,
                                      TRUE);

    /* reload satellites */
    mod_mgr_reload_sats();
}

/* Update TLE from local files */
static void menubar_tle_local_cb(GtkWidget * widget, gpointer data)
{
    gchar          *dir;        /* selected directory */
    GtkWidget      *dir_chooser;        /* directory chooser button */
    GtkWidget      *dialog;     /* dialog window  */
    GtkWidget      *label;      /* misc labels */
    GtkWidget      *progress;   /* progress indicator */
    GtkWidget      *label1, *label2;    /* activitity and stats labels */
    GtkWidget      *box;
    gint            response;   /* dialog response */
    gboolean        doupdate = FALSE;

    (void)widget;
    (void)data;

    /* get last used directory */
    dir = sat_cfg_get_str(SAT_CFG_STR_TLE_FILE_DIR);

    /* if there is no last used dir fall back to $HOME */
    if (dir == NULL)
    {
        dir = g_strdup(g_get_home_dir());
    }

    /* create file chooser */
    dir_chooser = gtk_file_chooser_button_new(_("Select directory"),
                                              GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
    gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(dir_chooser), dir);
    g_free(dir);

    /* create label */
    label = gtk_label_new(_("Select TLE directory:"));

    /* pack label and chooser into a hbox */
    box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_set_homogeneous(GTK_BOX(box), FALSE);
    gtk_box_pack_start(GTK_BOX(box), label, TRUE, TRUE, 5);
    gtk_box_pack_start(GTK_BOX(box), dir_chooser, TRUE, TRUE, 5);
    gtk_widget_show_all(box);

    /* create the dalog */
    dialog = gtk_dialog_new_with_buttons(_("Update TLE from files"),
                                         GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         "_Cancel", GTK_RESPONSE_REJECT,
                                         "_OK", GTK_RESPONSE_ACCEPT, NULL);
    gtk_box_pack_start(GTK_BOX
                       (gtk_dialog_get_content_area(GTK_DIALOG(dialog))), box,
                       TRUE, TRUE, 30);

    response = gtk_dialog_run(GTK_DIALOG(dialog));

    if (response == GTK_RESPONSE_ACCEPT)
        doupdate = TRUE;
    else
        doupdate = FALSE;

    /* get directory before we destroy the dialog */
    dir = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dir_chooser));

    /* nuke the dialog */
    gtk_widget_destroy(dialog);

    if (doupdate)
    {
        sat_log_log(SAT_LOG_LEVEL_INFO, _("%s: Running TLE update from %s"),
                    __func__, dir);

        /* store last used TLE dir */
        sat_cfg_set_str(SAT_CFG_STR_TLE_FILE_DIR, dir);

        /* create new dialog with progress indicator */
        dialog = gtk_dialog_new_with_buttons(_("TLE Update"),
                                             GTK_WINDOW(app),
                                             GTK_DIALOG_MODAL |
                                             GTK_DIALOG_DESTROY_WITH_PARENT,
                                             "_Close", GTK_RESPONSE_ACCEPT,
                                             NULL);
        gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),
                                          GTK_RESPONSE_ACCEPT, FALSE);

        /* create a vbox */
        box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_set_homogeneous(GTK_BOX(box), FALSE);
        gtk_container_set_border_width(GTK_CONTAINER(box), 20);

        /* add static label */
        label = gtk_label_new(NULL);
        g_object_set(label, "xalign", 0.5, "yalign", 0.5, NULL);
        gtk_label_set_markup(GTK_LABEL(label),
                             _("<b>Updating TLE files from files</b>"));
        gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);

        /* activity label */
        label1 = gtk_label_new("...");
        g_object_set(label1, "xalign", 0.5, "yalign", 0.5, NULL);
        gtk_box_pack_start(GTK_BOX(box), label1, FALSE, FALSE, 0);

        /* add progress bar */
        progress = gtk_progress_bar_new();
        gtk_box_pack_start(GTK_BOX(box), progress, FALSE, FALSE, 10);

        /* statistics */
        label2 = gtk_label_new(_("Satellites updated:\t 0\n"
                                 "Satellites skipped:\t 0\n"
                                 "Missing Satellites:\t 0\n"));
        gtk_box_pack_start(GTK_BOX(box), label2, TRUE, TRUE, 0);

        /* finalise dialog */
        gtk_container_add(GTK_CONTAINER
                          (gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                          box);
        g_signal_connect_swapped(dialog, "response",
                                 G_CALLBACK(gtk_widget_destroy), dialog);

        gtk_widget_show_all(dialog);

        /* Force the drawing queue to be processed otherwise the dialog
           may not appear before we enter the TLE updating func
           - see Gtk+ FAQ http://www.gtk.org/faq/#AEN602
         */
        while (g_main_context_iteration(NULL, FALSE));

        /* update TLE */
        tle_update_from_files(dir, NULL, FALSE, progress, label1, label2);

        /* set progress bar to 100% */
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), 1.0);

        gtk_label_set_text(GTK_LABEL(label1), _("Finished"));

        /* enable close button */
        gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),
                                          GTK_RESPONSE_ACCEPT, TRUE);
    }

    if (dir)
        g_free(dir);

    /* reload satellites */
    mod_mgr_reload_sats();
}

static void
menubar_import_omm_csv_cb(GtkWidget *widget, gpointer user_data)
{
    GtkWidget *chooser;
    GtkFileFilter *filter;
    gchar *csv_path = NULL;

    (void)widget;
    (void)user_data;

    chooser = gtk_file_chooser_dialog_new(_("Import CelesTrak OMM CSV"),
                                          GTK_WINDOW(app),
                                          GTK_FILE_CHOOSER_ACTION_OPEN,
                                          _("_Cancel"), GTK_RESPONSE_CANCEL,
                                          _("_Import"), GTK_RESPONSE_ACCEPT,
                                          NULL);
    filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, _("CSV files"));
    gtk_file_filter_add_pattern(filter, "*.csv");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser), filter);

    if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT)
        csv_path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
    gtk_widget_destroy(chooser);
    if (csv_path == NULL)
        return;

    {
        OmmImportTaskData *task_data = g_new0(OmmImportTaskData, 1);
        GTask *task;
        GtkWidget *label;

        if (!orbital_source_scheduler_begin_external_operation(
                &task_data->cancellable))
        {
            GtkWidget *message = gtk_message_dialog_new(
                GTK_WINDOW(app), GTK_DIALOG_MODAL |
                GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING,
                GTK_BUTTONS_OK,
                _("An orbital-data operation is already running or shutting down."));
            gtk_dialog_run(GTK_DIALOG(message));
            gtk_widget_destroy(message);
            g_free(task_data);
            g_free(csv_path);
            return;
        }
        task_data->operation_active = TRUE;
        task_data->csv_path = csv_path;
        task_data->satdata_directory = get_satdata_dir();
        task_data->progress_dialog = g_object_ref_sink(gtk_dialog_new());
        gtk_window_set_title(GTK_WINDOW(task_data->progress_dialog),
                             _("Importing orbital elements"));
        gtk_window_set_transient_for(GTK_WINDOW(task_data->progress_dialog),
                                     GTK_WINDOW(app));
        gtk_window_set_modal(GTK_WINDOW(task_data->progress_dialog), TRUE);
        gtk_window_set_destroy_with_parent(
            GTK_WINDOW(task_data->progress_dialog), TRUE);
        label = gtk_label_new(_("Reading and validating OMM CSV records..."));
        gtk_container_set_border_width(
            GTK_CONTAINER(gtk_dialog_get_content_area(
                GTK_DIALOG(task_data->progress_dialog))), 20);
        gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(
                                           GTK_DIALOG(task_data->progress_dialog))),
                          label);
        gtk_widget_show_all(task_data->progress_dialog);

        task = g_task_new(NULL, task_data->cancellable, omm_import_done, NULL);
        g_task_set_task_data(task, task_data, omm_import_task_data_free);
        g_task_run_in_thread(task, omm_import_worker);
        g_object_unref(task);
    }
}

static void
orbital_source_store_refresh(OrbitalSourceDialogContext *context)
{
    GtkTreeIter iter;
    guint i;

    gtk_list_store_clear(context->store);
    for (i = 0; i < context->sources->len; i++)
    {
        OrbitalSource *source = g_ptr_array_index(context->sources, i);
        const gchar *status =
            source->last_error != NULL ? source->last_error :
            (source->last_success != NULL ? source->last_success :
             "Never updated");
        gtk_list_store_append(context->store, &iter);
        gtk_list_store_set(context->store, &iter,
                           0, source->name,
                           1, source->url,
                           2, source->format,
                           3, source->enabled,
                           4, source->builtin ? "Built-in" : "Custom",
                           5, status,
                           6, source->priority,
                           7, source->group != NULL ? source->group : "",
                           8, source->id,
                           -1);
    }
}

static OrbitalSource *
orbital_source_selected(OrbitalSourceDialogContext *context)
{
    GtkTreeSelection *selection =
        gtk_tree_view_get_selection(context->tree);
    GtkTreeModel *model;
    GtkTreeIter iter;
    gchar *id = NULL;
    guint i;

    if (!gtk_tree_selection_get_selected(selection, &model, &iter))
        return NULL;
    gtk_tree_model_get(model, &iter, 8, &id, -1);
    if (id == NULL)
        return NULL;
    for (i = 0; i < context->sources->len; i++)
    {
        OrbitalSource *source = g_ptr_array_index(context->sources, i);
        if (g_strcmp0(source->id, id) == 0)
        {
            g_free(id);
            return source;
        }
    }
    g_free(id);
    return NULL;
}

static void
orbital_source_show_save_error(const gchar *operation, GError *error)
{
    GtkWidget *dialog;
    dialog = gtk_message_dialog_new(GTK_WINDOW(app),
                                    GTK_DIALOG_MODAL |
                                    GTK_DIALOG_DESTROY_WITH_PARENT,
                                    GTK_MESSAGE_ERROR,
                                    GTK_BUTTONS_OK,
                                    _("Could not %s orbital source settings: %s"),
                                    operation,
                                    error != NULL ? error->message :
                                    _("Unknown error"));
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

static void
orbital_source_toggle_cb(GtkButton *button, gpointer user_data)
{
    OrbitalSourceDialogContext *context = user_data;
    OrbitalSource *source = orbital_source_selected(context);
    GError *error = NULL;
    (void)button;
    if (source == NULL)
        return;
    source->enabled = !source->enabled;
    if (!orbital_sources_save(context->sources, &error))
    {
        source->enabled = !source->enabled;
        orbital_source_show_save_error(_("update"), error);
        g_clear_error(&error);
    }
    orbital_source_store_refresh(context);
}

static void
orbital_update_progress_cb(const gchar *source_name,
                           const gchar *status,
                           guint completed,
                           guint total,
                           gpointer user_data)
{
    OrbitalUpdateDialogContext *context = user_data;
    GtkWidget *label;
    GtkWidget *progress;
    gchar *text;

    if (orbital_source_scheduler_is_shutting_down())
        return;
    label = g_weak_ref_get(&context->label);
    progress = g_weak_ref_get(&context->progress);
    if (label == NULL || progress == NULL)
    {
        g_clear_object(&label);
        g_clear_object(&progress);
        return;
    }

    text = g_strdup_printf("%s: %s (%u/%u)",
                           source_name != NULL ? source_name : "Source",
                           status != NULL ? status : "",
                           completed, total);
    gtk_label_set_text(GTK_LABEL(label), text);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress),
                                  total > 0 ? (gdouble) completed / total : 0.0);
    g_free(text);
    g_object_unref(label);
    g_object_unref(progress);
}

static void
orbital_update_done_cb(OrbitalUpdateSummary *summary,
                       GPtrArray *issues,
                       gpointer user_data)
{
    OrbitalUpdateDialogContext *context = user_data;
    GtkWidget *window;
    GtkWidget *dialog;
    GtkWidget *message;
    GString *text;
    guint i;
    const gchar *overall;

    window = g_weak_ref_get(&context->window);
    dialog = g_weak_ref_get(&context->dialog);
    if (dialog != NULL)
        gtk_widget_destroy(dialog);
    g_clear_object(&dialog);
    if (orbital_source_scheduler_is_shutting_down() || window == NULL)
    {
        g_clear_object(&window);
        g_clear_object(&context->cancellable);
        g_weak_ref_clear(&context->window);
        g_weak_ref_clear(&context->dialog);
        g_weak_ref_clear(&context->label);
        g_weak_ref_clear(&context->progress);
        g_free(context);
        return;
    }

    text = g_string_new(NULL);
    if (summary->cancelled)
        overall = "Cancelled";
    else if (summary->sources_failed == 0)
        overall = "Complete";
    else
        overall = "Partial";
    g_string_append_printf(text,
                           _("Orbital update: %s\n"
                             "Cancelled: %s\n"
                             "Sources attempted: %u\n"
                             "Successful sources: %u\n"
                             "Failed sources: %u\n"
                             "Unchanged sources: %u\n"
                             "Records downloaded: %u\n"
                             "New satellites: %u\n"
                             "Updated orbital records: %u\n"
                             "Unchanged records: %u\n"
                             "Duplicate records: %u\n"
                             "Invalid records: %u"),
                           overall,
                           summary->cancelled ? _("Yes") : _("No"),
                           summary->sources_attempted,
                           summary->sources_successful,
                           summary->sources_failed,
                           summary->sources_unchanged,
                           summary->records_downloaded,
                           summary->records_added,
                           summary->records_updated,
                           summary->records_unchanged,
                           summary->records_duplicates,
                           summary->records_invalid);
    for (i = 0; issues != NULL && i < issues->len && i < 10; i++)
        g_string_append_printf(text, "\n%s",
                               (gchar *) g_ptr_array_index(issues, i));
    if (issues != NULL && issues->len > 10)
        g_string_append_printf(text, _("\n...and %u more issue(s)."),
                               issues->len - 10);
    message = gtk_message_dialog_new(GTK_WINDOW(window),
                                     GTK_DIALOG_MODAL |
                                     GTK_DIALOG_DESTROY_WITH_PARENT,
                                     GTK_MESSAGE_INFO,
                                     GTK_BUTTONS_OK,
                                     "%s", text->str);
    g_string_free(text, TRUE);
    gtk_dialog_run(GTK_DIALOG(message));
    gtk_widget_destroy(message);
    g_object_unref(window);
    g_clear_object(&context->cancellable);
    g_weak_ref_clear(&context->window);
    g_weak_ref_clear(&context->dialog);
    g_weak_ref_clear(&context->label);
    g_weak_ref_clear(&context->progress);
    g_free(context);
}

static void
start_orbital_update_dialog(gboolean all, const gchar *source_id)
{
    OrbitalUpdateDialogContext *context = g_new0(OrbitalUpdateDialogContext, 1);
    GtkWidget *content;
    GtkWidget *box;

    context->cancellable = g_cancellable_new();
    g_weak_ref_init(&context->window, NULL);
    g_weak_ref_init(&context->dialog, NULL);
    g_weak_ref_init(&context->label, NULL);
    g_weak_ref_init(&context->progress, NULL);
    {
        GtkWidget *dialog = gtk_dialog_new_with_buttons(
            _("Updating orbital data"), GTK_WINDOW(app),
            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            _("_Cancel"), GTK_RESPONSE_CANCEL, NULL);
        g_weak_ref_set(&context->window, G_OBJECT(app));
        g_weak_ref_set(&context->dialog, G_OBJECT(dialog));
        content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
        box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(box), 12);
        {
            GtkWidget *label = gtk_label_new(_("Preparing update..."));
            GtkWidget *progress = gtk_progress_bar_new();
            gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(progress), TRUE);
            gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), progress, FALSE, FALSE, 0);
            gtk_container_add(GTK_CONTAINER(content), box);
            g_weak_ref_set(&context->label, G_OBJECT(label));
            g_weak_ref_set(&context->progress, G_OBJECT(progress));
        }
        g_signal_connect_swapped(dialog, "response",
                                 G_CALLBACK(g_cancellable_cancel),
                                 context->cancellable);
        gtk_widget_show_all(dialog);
    }

    if (all)
        orbital_source_scheduler_update_now_async(context->cancellable,
                                                  orbital_update_progress_cb,
                                                  orbital_update_done_cb,
                                                  context);
    else
        orbital_source_scheduler_update_source_async(source_id,
                                                     context->cancellable,
                                                     orbital_update_progress_cb,
                                                     orbital_update_done_cb,
                                                     context);
}

static void
orbital_update_all_cb(GtkButton *button, gpointer user_data)
{
    (void)button;
    (void)user_data;
    start_orbital_update_dialog(TRUE, NULL);
}

static void
orbital_source_update_cb(GtkButton *button, gpointer user_data)
{
    OrbitalSourceDialogContext *context = user_data;
    OrbitalSource *source = orbital_source_selected(context);
    (void)button;
    if (source != NULL)
        start_orbital_update_dialog(FALSE, source->id);
}

static void
orbital_schedule_widgets_free(gpointer data, GClosure *closure)
{
    (void)closure;
    g_free(data);
}

static void
orbital_schedule_save_cb(GtkButton *button, gpointer user_data)
{
    GtkWidget **widgets = user_data;
    GError *error = NULL;
    guint interval =
        (guint) gtk_spin_button_get_value(GTK_SPIN_BUTTON(widgets[0]));
    gboolean enabled =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widgets[1]));
    (void)button;
    if (interval < 300)
        interval = 300;
    if (!orbital_sources_save_auto_interval(interval, enabled, &error))
    {
        orbital_source_show_save_error(_("save update schedule"), error);
        g_clear_error(&error);
        return;
    }
    orbital_source_scheduler_stop();
    orbital_source_scheduler_start();
}

static void
orbital_source_remove_cb(GtkButton *button, gpointer user_data)
{
    OrbitalSourceDialogContext *context = user_data;
    OrbitalSource *source = orbital_source_selected(context);
    GPtrArray *remaining;
    GError *error = NULL;
    guint i;
    (void)button;
    if (source == NULL || source->builtin)
        return;
    remaining = g_ptr_array_new();
    for (i = 0; i < context->sources->len; i++)
    {
        OrbitalSource *candidate = g_ptr_array_index(context->sources, i);
        if (candidate != source)
            g_ptr_array_add(remaining, candidate);
    }
    if (!orbital_sources_save(remaining, &error))
    {
        orbital_source_show_save_error(_("remove"), error);
        g_clear_error(&error);
    }
    else
    {
        for (i = 0; i < context->sources->len; i++)
            if (g_ptr_array_index(context->sources, i) == source)
            {
                g_ptr_array_remove_index(context->sources, i);
                break;
            }
    }
    g_ptr_array_unref(remaining);
    orbital_source_store_refresh(context);
}

static void
orbital_source_add_cb(GtkButton *button, gpointer user_data)
{
    OrbitalSourceDialogContext *context = user_data;
    GtkWidget *dialog;
    GtkWidget *grid;
    GtkWidget *name_entry;
    GtkWidget *url_entry;
    GtkWidget *format_entry;
    gchar *id;
    GError *error = NULL;
    (void)button;

    dialog = gtk_dialog_new_with_buttons(_("Add Orbital Data Source"),
                                         GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         _("_Cancel"), GTK_RESPONSE_CANCEL,
                                         _("_Add"), GTK_RESPONSE_ACCEPT,
                                         NULL);
    grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 5);
    name_entry = gtk_entry_new();
    url_entry = gtk_entry_new();
    format_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(format_entry), "auto");
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("Name")), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), name_entry, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("URL")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), url_entry, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("Format")), 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), format_entry, 1, 2, 1, 1);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(
                        GTK_DIALOG(dialog))), grid);
    gtk_widget_show_all(dialog);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
    {
        const gchar *name = gtk_entry_get_text(GTK_ENTRY(name_entry));
        const gchar *url = gtk_entry_get_text(GTK_ENTRY(url_entry));
        const gchar *format = gtk_entry_get_text(GTK_ENTRY(format_entry));
        if (*name != '\0' && *url != '\0')
        {
            OrbitalSource *source = g_new0(OrbitalSource, 1);
            id = g_strdup_printf("custom-%u",
                                 g_random_int_range(100000, 999999));
            source->id = id;
            source->name = g_strdup(name);
            source->url = g_strdup(url);
            source->format = g_strdup(*format != '\0' ? format : "auto");
            source->enabled = TRUE;
            source->builtin = FALSE;
            source->priority = 50;
            g_ptr_array_add(context->sources, source);
            if (!orbital_sources_save(context->sources, &error))
            {
                g_ptr_array_remove_index(context->sources,
                                         context->sources->len - 1);
                orbital_source_show_save_error(_("add"), error);
                g_clear_error(&error);
            }
            orbital_source_store_refresh(context);
        }
    }
    gtk_widget_destroy(dialog);
}

static void
orbital_source_edit_cb(GtkButton *button, gpointer user_data)
{
    OrbitalSourceDialogContext *context = user_data;
    OrbitalSource *source = orbital_source_selected(context);
    GtkWidget *dialog;
    GtkWidget *grid;
    GtkWidget *url_entry;
    GtkWidget *format_entry;
    GtkWidget *priority_spin;
    GtkWidget *group_entry;
    gchar *old_url;
    gchar *old_format;
    gchar *old_group;
    guint old_priority;
    GError *error = NULL;
    (void)button;

    if (source == NULL)
        return;
    dialog = gtk_dialog_new_with_buttons(_("Edit Orbital Data Source"),
                                         GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         _("_Cancel"), GTK_RESPONSE_CANCEL,
                                         _("_Save"), GTK_RESPONSE_ACCEPT,
                                         NULL);
    grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 5);
    url_entry = gtk_entry_new();
    format_entry = gtk_entry_new();
    old_url = g_strdup(source->url);
    old_format = g_strdup(source->format);
    old_group = g_strdup(source->group);
    old_priority = source->priority;
    gtk_entry_set_text(GTK_ENTRY(url_entry),
                       source->url != NULL ? source->url : "");
    gtk_entry_set_text(GTK_ENTRY(format_entry),
                       source->format != NULL ? source->format : "auto");
    priority_spin = gtk_spin_button_new_with_range(0, 100, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(priority_spin),
                              source->priority);
    group_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(group_entry),
                       source->group != NULL ? source->group : "");
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("URL")), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), url_entry, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("Format")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), format_entry, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("Priority")), 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), priority_spin, 1, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("CelesTrak group")), 0, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), group_entry, 1, 3, 1, 1);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(
                        GTK_DIALOG(dialog))), grid);
    gtk_widget_show_all(dialog);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
    {
        if (!source->builtin)
            g_free(source->url);
        g_free(source->group);
        g_free(source->format);
        if (!source->builtin)
            source->url = g_strdup(gtk_entry_get_text(GTK_ENTRY(url_entry)));
        source->format = g_strdup(gtk_entry_get_text(GTK_ENTRY(format_entry)));
        source->priority =
            (guint) gtk_spin_button_get_value(GTK_SPIN_BUTTON(priority_spin));
        source->group =
            g_strdup(gtk_entry_get_text(GTK_ENTRY(group_entry)));
        if (!orbital_sources_save(context->sources, &error))
        {
            if (!source->builtin)
            {
                g_free(source->url);
                source->url = g_strdup(old_url);
            }
            g_free(source->format);
            source->format = g_strdup(old_format);
            g_free(source->group);
            source->group = g_strdup(old_group);
            source->priority = old_priority;
            orbital_source_show_save_error(_("save"), error);
            g_clear_error(&error);
        }
        orbital_source_store_refresh(context);
    }
    g_free(old_url);
    g_free(old_format);
    g_free(old_group);
    gtk_widget_destroy(dialog);
}

static void
menubar_orbital_sources_cb(GtkWidget *widget, gpointer user_data)
{
    GtkWidget *dialog;
    GtkWidget *box;
    GtkWidget *toolbar;
    GtkWidget *tree;
    GtkListStore *store;
    GtkCellRenderer *renderer;
    GtkTreeViewColumn *column;
    GtkWidget *button;
    GtkWidget *interval_spin;
    GtkWidget *auto_check;
    GPtrArray *sources;
    OrbitalSourceDialogContext *context;

    (void)widget;
    (void)user_data;

    sources = orbital_sources_load();
    dialog = gtk_dialog_new_with_buttons(_("Orbital Data Sources"),
                                         GTK_WINDOW(app),
                                         GTK_DIALOG_MODAL |
                                         GTK_DIALOG_DESTROY_WITH_PARENT,
                                         _("_Close"), GTK_RESPONSE_CLOSE,
                                         NULL);
    box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    store = gtk_list_store_new(9, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                               G_TYPE_BOOLEAN, G_TYPE_STRING, G_TYPE_STRING,
                               G_TYPE_UINT, G_TYPE_STRING, G_TYPE_STRING);
    tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    context = g_new0(OrbitalSourceDialogContext, 1);
    context->sources = sources;
    context->store = store;
    context->tree = GTK_TREE_VIEW(tree);
    orbital_source_store_refresh(context);
    g_object_unref(store);
    renderer = gtk_cell_renderer_toggle_new();
    column = gtk_tree_view_column_new_with_attributes(_("Enabled"), renderer,
                                                       "active", 3, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    renderer = gtk_cell_renderer_text_new();
    column = gtk_tree_view_column_new_with_attributes(_("Name"), renderer,
                                                       "text", 0, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    column = gtk_tree_view_column_new_with_attributes(_("URL"), renderer,
                                                       "text", 1, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    column = gtk_tree_view_column_new_with_attributes(_("Format"), renderer,
                                                       "text", 2, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    column = gtk_tree_view_column_new_with_attributes(_("Type"), renderer,
                                                       "text", 4, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    column = gtk_tree_view_column_new_with_attributes(_("Status"), renderer,
                                                       "text", 5, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    column = gtk_tree_view_column_new_with_attributes(_("Priority"), renderer,
                                                       "text", 6, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    column = gtk_tree_view_column_new_with_attributes(_("Group"), renderer,
                                                       "text", 7, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    {
        GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                       GTK_POLICY_AUTOMATIC,
                                       GTK_POLICY_AUTOMATIC);
        gtk_widget_set_size_request(scroll, 700, 260);
        gtk_container_add(GTK_CONTAINER(scroll), tree);
        gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 5);
    }

    toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    button = gtk_button_new_with_label(_("Update all"));
    g_signal_connect(button, "clicked",
                     G_CALLBACK(orbital_update_all_cb), NULL);
    gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 0);
    button = gtk_button_new_with_label(_("Update selected"));
    g_signal_connect(button, "clicked",
                     G_CALLBACK(orbital_source_update_cb), context);
    gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 0);
    interval_spin = gtk_spin_button_new_with_range(300, 604800, 300);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(interval_spin),
                              orbital_sources_load_auto_interval());
    gtk_box_pack_start(GTK_BOX(toolbar), gtk_label_new(_("Interval (seconds)")),
                       FALSE, FALSE, 5);
    gtk_box_pack_start(GTK_BOX(toolbar), interval_spin, FALSE, FALSE, 0);
    auto_check = gtk_check_button_new_with_label(_("Auto update"));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(auto_check),
                                 orbital_sources_load_auto_enabled());
    gtk_box_pack_start(GTK_BOX(toolbar), auto_check, FALSE, FALSE, 5);
    {
        GtkWidget **schedule_widgets = g_new(GtkWidget *, 2);
        schedule_widgets[0] = interval_spin;
        schedule_widgets[1] = auto_check;
        button = gtk_button_new_with_label(_("Save schedule"));
        g_signal_connect_data(button, "clicked",
                              G_CALLBACK(orbital_schedule_save_cb),
                              schedule_widgets,
                              orbital_schedule_widgets_free, 0);
        gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 5);
    }
    button = gtk_button_new_with_label(_("Enable/Disable"));
    g_signal_connect(button, "clicked",
                     G_CALLBACK(orbital_source_toggle_cb), context);
    gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 0);
    button = gtk_button_new_with_label(_("Add custom"));
    g_signal_connect(button, "clicked",
                     G_CALLBACK(orbital_source_add_cb), context);
    gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 0);
    button = gtk_button_new_with_label(_("Edit custom"));
    g_signal_connect(button, "clicked",
                     G_CALLBACK(orbital_source_edit_cb), context);
    gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 0);
    button = gtk_button_new_with_label(_("Remove custom"));
    g_signal_connect(button, "clicked",
                     G_CALLBACK(orbital_source_remove_cb), context);
    gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), toolbar, FALSE, FALSE, 5);
    gtk_widget_show_all(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    g_free(context);
    g_ptr_array_unref(sources);
}

#ifdef GPREDICT_GTK_TESTING
GtkWidget *
menubar_test_orbital_sources_action(void)
{
    GtkWidget *item =
        gtk_menu_item_new_with_mnemonic(_("Orbital data _sources"));
    g_signal_connect(item, "activate",
                     G_CALLBACK(menubar_orbital_sources_cb), NULL);
    return item;
}
#endif

static void menubar_help_cb(GtkWidget * widget, gpointer data)
{
    GtkWidget      *dialog;
    GtkWidget      *button;

    (void)widget;
    (void)data;

    dialog = gtk_message_dialog_new(GTK_WINDOW(app),
                                    GTK_DIALOG_MODAL |
                                    GTK_DIALOG_DESTROY_WITH_PARENT,
                                    GTK_MESSAGE_INFO,
                                    GTK_BUTTONS_CLOSE,
                                    _("A comprehensive PDF user manual and \n"
                                      "video tutorials are available from the \n"
                                      "Gpredict website:"));

    button = gtk_link_button_new("https://oz9aec.dk/gpredict/documents.php");
    gtk_widget_show(button);

    gtk_box_pack_start(GTK_BOX
                       (gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                       button, FALSE, FALSE, 0);

    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

static void menubar_license_cb(GtkWidget * widget, gpointer data)
{
    (void)widget;
    (void)data;

    gpredict_help_show_txt("COPYING");
}

static void menubar_news_cb(GtkWidget * widget, gpointer data)
{
    (void)widget;
    (void)data;

    gpredict_help_show_txt("NEWS");
}

static void menubar_authors_cb(GtkWidget * widget, gpointer data)
{
    (void)widget;
    (void)data;

    gpredict_help_show_txt("AUTHORS");
}

static void menubar_about_cb(GtkWidget * widget, gpointer data)
{
    (void)widget;
    (void)data;

    about_dialog_create();
}

#define ACCEL_PATH_QUIT g_intern_static_string("<Gpredict>/File/Quit")

static void create_file_menu_items(GtkMenuShell * menu,
                                   GtkAccelGroup * accel_group)
{
    GtkWidget      *menu_item;

    if (menu == NULL)
        return;

    menu_item = gtk_menu_item_new_with_mnemonic(_("_New module"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_new_mod_cb),
                     NULL);
    gtk_widget_add_accelerator(menu_item, "activate", accel_group, GDK_KEY_n,
                               GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("_Open module"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_open_mod_cb),
                     NULL);
    gtk_widget_add_accelerator(menu_item, "activate", accel_group, GDK_KEY_o,
                               GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_separator_menu_item_new();
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("_Log browser"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_message_log),
                     NULL);
    gtk_widget_add_accelerator(menu_item, "activate", accel_group, GDK_KEY_l,
                               GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_separator_menu_item_new();
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("_Quit"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_app_exit_cb),
                     NULL);
    gtk_widget_add_accelerator(menu_item, "activate", accel_group, GDK_KEY_q,
                               GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append(menu, menu_item);
}

static void create_edit_menu_items(GtkMenuShell * menu)
{
    GtkWidget      *menu_item;

    if (menu == NULL)
        return;

    menu_item = gtk_menu_item_new_with_mnemonic(_("Update TLE data from _network"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_tle_net_cb),
                     NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("Update TLE data from local _files"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_tle_local_cb),
                     NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("Import OMM _CSV file..."));
    g_signal_connect(menu_item, "activate",
                     G_CALLBACK(menubar_import_omm_csv_cb), NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("Update transponder data"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_trsp_net_cb),
                     NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("Orbital data _sources"));
    g_signal_connect(menu_item, "activate",
                     G_CALLBACK(menubar_orbital_sources_cb), NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_separator_menu_item_new();
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("_Preferences"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_pref_cb), NULL);
    gtk_menu_shell_append(menu, menu_item);
}

static void create_help_menu_items(GtkMenuShell * menu,
                                   GtkAccelGroup * accel_group)
{
    GtkWidget      *menu_item;

    if (menu == NULL)
        return;

    menu_item = gtk_menu_item_new_with_mnemonic(_("_Online help"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_help_cb), NULL);
    gtk_widget_add_accelerator(menu_item, "activate", accel_group,
                               GDK_KEY_F1, 0, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_separator_menu_item_new();
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("_License"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_license_cb),
                     NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("_News"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_news_cb), NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("A_uthors"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_authors_cb), NULL);
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_separator_menu_item_new();
    gtk_menu_shell_append(menu, menu_item);

    menu_item = gtk_menu_item_new_with_mnemonic(_("_About Gpredict"));
    g_signal_connect(menu_item, "activate", G_CALLBACK(menubar_about_cb),
                     NULL);
    gtk_menu_shell_append(menu, menu_item);
}

GtkWidget      *menubar_create(GtkWidget * window)
{
    GtkWidget      *menubar;
    GtkWidget      *submenu;
    GtkWidget      *submenu_item;
    GtkAccelGroup  *accel_group;

    (void)window;

    menubar = gtk_menu_bar_new();
    accel_group = gtk_accel_group_new();
    gtk_window_add_accel_group(GTK_WINDOW(window), accel_group);

    submenu = gtk_menu_new();
    submenu_item = gtk_menu_item_new_with_mnemonic(_("_File"));
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), submenu_item);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(submenu_item), submenu);
    create_file_menu_items(GTK_MENU_SHELL(submenu), accel_group);

    submenu = gtk_menu_new();
    submenu_item = gtk_menu_item_new_with_mnemonic(_("_Edit"));
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), submenu_item);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(submenu_item), submenu);
    create_edit_menu_items(GTK_MENU_SHELL(submenu));

    submenu = gtk_menu_new();
    submenu_item = gtk_menu_item_new_with_mnemonic(_("_Help"));
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), submenu_item);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(submenu_item), submenu);
    create_help_menu_items(GTK_MENU_SHELL(submenu), accel_group);

    return menubar;
}
