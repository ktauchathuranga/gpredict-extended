#include "orbital-source.h"

#include <curl/curl.h>
#include <string.h>

#ifndef ORBITAL_SOURCE_CONNECT_TIMEOUT_SECONDS
#define ORBITAL_SOURCE_CONNECT_TIMEOUT_SECONDS 10L
#endif

#ifndef ORBITAL_SOURCE_TIMEOUT_SECONDS
#define ORBITAL_SOURCE_TIMEOUT_SECONDS 60L
#endif
#ifndef ORBITAL_SOURCE_RESPONSE_TIMEOUT_SECONDS
#define ORBITAL_SOURCE_RESPONSE_TIMEOUT_SECONDS 30L
#endif

#include "compat.h"

#define BUILTIN_CELESTRAK_ID "builtin-celestrak-active"
#define BUILTIN_AMSAT_ID "builtin-amsat-tle"

static gchar *
source_config_path(void)
{
    gchar *dir = get_user_conf_dir();
    gchar *satdir = g_build_filename(dir, "satdata", NULL);
    gchar *path = g_build_filename(satdir, "orbital-sources.conf", NULL);
    g_free(satdir);
    g_free(dir);
    return path;
}

void
orbital_source_free(OrbitalSource *source)
{
    if (source == NULL)
        return;
    g_free(source->id);
    g_free(source->name);
    g_free(source->url);
    g_free(source->format);
    g_free(source->etag);
    g_free(source->last_modified);
    g_free(source->last_attempt);
    g_free(source->last_success);
    g_free(source->last_error);
    g_free(source->group);
    g_free(source);
}

void
orbital_download_result_free(OrbitalDownloadResult *result)
{
    if (result == NULL)
        return;
    g_free(result->body);
    g_free(result->content_type);
    g_free(result->etag);
    g_free(result->last_modified);
    g_free(result);
}

static OrbitalSource *
new_source(const gchar *id, const gchar *name, const gchar *url,
           const gchar *format, gboolean enabled, gboolean builtin,
           guint priority)
{
    OrbitalSource *source = g_new0(OrbitalSource, 1);
    source->id = g_strdup(id);
    source->name = g_strdup(name);
    source->url = g_strdup(url);
    source->format = g_strdup(format);
    source->enabled = enabled;
    source->builtin = builtin;
    source->priority = priority;
    if (g_strcmp0(id, BUILTIN_CELESTRAK_ID) == 0)
        source->group = g_strdup("active");
    return source;
}

GPtrArray *
orbital_sources_add_builtin(GPtrArray *sources)
{
    gboolean celestrak = FALSE;
    gboolean amsat = FALSE;
    guint i;

    g_return_val_if_fail(sources != NULL, NULL);
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *source = g_ptr_array_index(sources, i);
        if (g_strcmp0(source->id, BUILTIN_CELESTRAK_ID) == 0)
            celestrak = TRUE;
        if (g_strcmp0(source->id, BUILTIN_AMSAT_ID) == 0)
            amsat = TRUE;
    }
    if (!celestrak)
    {
        g_ptr_array_add(sources,
                        new_source(BUILTIN_CELESTRAK_ID,
                                   "CelesTrak GP active satellites",
                                   "https://celestrak.org/NORAD/elements/gp.php?"
                                   "GROUP=active&FORMAT=json",
                                   "json", TRUE, TRUE, 10));
    }
    if (!amsat)
    {
        g_ptr_array_add(sources,
                        new_source(BUILTIN_AMSAT_ID,
                                   "AMSAT orbital data",
                                   "https://www.amsat.org/tle/current/nasabare.txt",
                                   "tle", TRUE, TRUE, 20));
    }
    return sources;
}

static gint
orbital_source_priority_compare(gconstpointer a, gconstpointer b)
{
    const OrbitalSource *sa = *((OrbitalSource **) a);
    const OrbitalSource *sb = *((OrbitalSource **) b);
    if (sa->priority < sb->priority)
        return -1;
    if (sa->priority > sb->priority)
        return 1;
    return g_strcmp0(sa->id, sb->id);
}

GPtrArray *
orbital_sources_load(void)
{
    GPtrArray *sources = g_ptr_array_new_with_free_func(
        (GDestroyNotify) orbital_source_free);
    GKeyFile *key_file = g_key_file_new();
    gchar *path = source_config_path();
    gchar **groups;
    gsize groups_length = 0;
    GError *error = NULL;
    guint i;

    if (g_key_file_load_from_file(key_file, path, G_KEY_FILE_NONE, &error))
    {
        groups = g_key_file_get_groups(key_file, &groups_length);
        for (i = 0; i < (guint) groups_length; i++)
        {
            const gchar *group = groups[i];
            if (!g_str_has_prefix(group, "OrbitalSource "))
                continue;
            {
                OrbitalSource *source = g_new0(OrbitalSource, 1);
                source->id = g_strdup(group + strlen("OrbitalSource "));
                source->name = g_key_file_get_string(key_file, group, "Name", NULL);
                source->url = g_key_file_get_string(key_file, group, "URL", NULL);
                source->format = g_key_file_get_string(key_file, group, "Format", NULL);
                source->etag = g_key_file_get_string(key_file, group, "ETag", NULL);
                source->last_modified =
                    g_key_file_get_string(key_file, group, "Last-Modified", NULL);
                source->last_attempt =
                    g_key_file_get_string(key_file, group, "Last-Attempt", NULL);
                source->last_success =
                    g_key_file_get_string(key_file, group, "Last-Success", NULL);
                source->last_error =
                    g_key_file_get_string(key_file, group, "Last-Error", NULL);
                source->group =
                    g_key_file_get_string(key_file, group, "Group", NULL);
                source->priority = g_key_file_get_uint64(key_file, group,
                                                         "Priority", NULL);
                source->enabled =
                    g_key_file_get_boolean(key_file, group, "Enabled", NULL);
                source->builtin =
                    g_key_file_get_boolean(key_file, group, "Builtin", NULL);
                g_ptr_array_add(sources, source);
            }
        }
        g_strfreev(groups);
    }
    g_clear_error(&error);
    g_key_file_unref(key_file);
    g_free(path);
    orbital_sources_add_builtin(sources);
    g_ptr_array_sort(sources, orbital_source_priority_compare);
    return sources;
}

gboolean
orbital_sources_save(GPtrArray *sources, GError **error)
{
    GKeyFile *key_file = g_key_file_new();
    gchar *path = source_config_path();
    gchar *dir = g_path_get_dirname(path);
    gchar *data;
    guint i;
    gboolean ok;

    g_mkdir_with_parents(dir, 0700);
    g_key_file_load_from_file(key_file, path,
                              G_KEY_FILE_KEEP_COMMENTS |
                              G_KEY_FILE_KEEP_TRANSLATIONS, NULL);
    {
        gsize group_count = 0;
        gchar **groups = g_key_file_get_groups(key_file, &group_count);
        gsize i;
        for (i = 0; i < group_count; i++)
        {
            if (g_str_has_prefix(groups[i], "OrbitalSource "))
                g_key_file_remove_group(key_file, groups[i], NULL);
        }
        g_strfreev(groups);
    }
    for (i = 0; i < sources->len; i++)
    {
        OrbitalSource *source = g_ptr_array_index(sources, i);
        gchar *group = g_strdup_printf("OrbitalSource %s", source->id);
        g_key_file_set_string(key_file, group, "Name",
                              source->name != NULL ? source->name : "");
        g_key_file_set_string(key_file, group, "URL",
                              source->url != NULL ? source->url : "");
        g_key_file_set_string(key_file, group, "Format",
                              source->format != NULL ? source->format : "auto");
        g_key_file_set_uint64(key_file, group, "Priority", source->priority);
        g_key_file_set_boolean(key_file, group, "Enabled", source->enabled);
        g_key_file_set_boolean(key_file, group, "Builtin", source->builtin);
#define SET_OPTIONAL(key, field) \
        if (source->field != NULL) g_key_file_set_string(key_file, group, key, source->field)
        SET_OPTIONAL("ETag", etag);
        SET_OPTIONAL("Last-Modified", last_modified);
        SET_OPTIONAL("Last-Attempt", last_attempt);
        SET_OPTIONAL("Last-Success", last_success);
        SET_OPTIONAL("Last-Error", last_error);
#undef SET_OPTIONAL
        if (source->group != NULL)
            g_key_file_set_string(key_file, group, "Group", source->group);
        g_free(group);
    }
    data = g_key_file_to_data(key_file, NULL, error);
    ok = data != NULL && g_file_set_contents(path, data, -1, error);
    g_free(data);
    g_free(dir);
    g_free(path);
    g_key_file_unref(key_file);
    return ok;
}

guint
orbital_sources_load_auto_interval(void)
{
    GKeyFile *key_file = g_key_file_new();
    gchar *path = source_config_path();
    GError *error = NULL;
    guint interval = 7200;

    if (g_key_file_load_from_file(key_file, path, G_KEY_FILE_NONE, &error))
    {
        guint64 value = g_key_file_get_uint64(key_file, "OrbitalUpdates",
                                              "Interval-Seconds", &error);
        if (error == NULL && value >= 300)
            interval = value > G_MAXUINT ? G_MAXUINT : (guint) value;
    }
    g_clear_error(&error);
    g_key_file_unref(key_file);
    g_free(path);
    return interval;
}

gboolean
orbital_sources_load_auto_enabled(void)
{
    GKeyFile *key_file = g_key_file_new();
    gchar *path = source_config_path();
    gboolean enabled = TRUE;
    GError *error = NULL;

    if (g_key_file_load_from_file(key_file, path, G_KEY_FILE_NONE, &error))
    {
        gboolean configured =
            g_key_file_get_boolean(key_file, "OrbitalUpdates", "Enabled",
                                   &error);
        if (error == NULL)
            enabled = configured;
    }
    g_clear_error(&error);
    g_key_file_unref(key_file);
    g_free(path);
    return enabled;
}

gboolean
orbital_sources_save_auto_interval(guint seconds, gboolean enabled,
                                   GError **error)
{
    GKeyFile *key_file = g_key_file_new();
    gchar *path = source_config_path();
    gchar *dir = g_path_get_dirname(path);
    gchar *data;
    gboolean ok;

    g_mkdir_with_parents(dir, 0700);
    g_key_file_load_from_file(key_file, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_uint64(key_file, "OrbitalUpdates", "Interval-Seconds",
                          seconds);
    g_key_file_set_boolean(key_file, "OrbitalUpdates", "Enabled", enabled);
    data = g_key_file_to_data(key_file, NULL, error);
    ok = data != NULL && g_file_set_contents(path, data, -1, error);
    g_free(data);
    g_free(dir);
    g_free(path);
    g_key_file_unref(key_file);
    return ok;
}

typedef struct
{
    GString *body;
    gchar *content_type;
    gchar *etag;
    gchar *last_modified;
    gchar *location;
    gboolean tcp_connected;
    gboolean tls_started;
    gboolean dns_resolution_timed_out;
} CurlDownloadContext;

#ifdef GPREDICT_TESTING
static OrbitalSourceResolverTestHook resolver_test_hook;
static gpointer resolver_test_hook_data;

void
orbital_source_set_resolver_test_hook(OrbitalSourceResolverTestHook hook,
                                      gpointer user_data)
{
    resolver_test_hook = hook;
    resolver_test_hook_data = user_data;
}
#endif

static size_t
download_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    CurlDownloadContext *context = userdata;
    gsize length = size * nmemb;
    g_string_append_len(context->body, ptr, (gssize) length);
    return length;
}

static size_t
download_header_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    CurlDownloadContext *context = userdata;
    gsize length = size * nmemb;
    gchar *line = g_strndup(ptr, length);
    gchar *colon = strchr(line, ':');

    if (colon != NULL)
    {
        *colon = '\0';
        g_strstrip(colon + 1);
        if (g_ascii_strcasecmp(line, "ETag") == 0)
        {
            g_free(context->etag);
            context->etag = g_strdup(colon + 1);
        }
        else if (g_ascii_strcasecmp(line, "Last-Modified") == 0)
        {
            g_free(context->last_modified);
            context->last_modified = g_strdup(colon + 1);
        }
        else if (g_ascii_strcasecmp(line, "Content-Type") == 0)
        {
            g_free(context->content_type);
            context->content_type = g_strdup(colon + 1);
        }
        else if (g_ascii_strcasecmp(line, "Location") == 0)
        {
            g_free(context->location);
            context->location = g_strdup(colon + 1);
        }
    }
    g_free(line);
    return length;
}

static int
download_progress_cb(void *userdata, curl_off_t dltotal, curl_off_t dlnow,
                     curl_off_t ultotal, curl_off_t ulnow)
{
    GCancellable *cancellable = userdata;
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;
    return cancellable != NULL && g_cancellable_is_cancelled(cancellable);
}

static int
download_debug_cb(CURL *curl, curl_infotype type, char *data, size_t size,
                  void *userdata)
{
    CurlDownloadContext *context = userdata;

    (void)curl;
    if (type == CURLINFO_TEXT &&
        g_strstr_len(data, (gssize) size, "Connected to") != NULL)
        context->tcp_connected = TRUE;
    else if (type == CURLINFO_SSL_DATA_IN || type == CURLINFO_SSL_DATA_OUT)
        context->tls_started = TRUE;
    return 0;
}

typedef struct
{
    gatomicrefcount refs;
    GMutex mutex;
    GCond completed_cond;
    GResolver *resolver;
    gchar *host;
    GList *addresses;
    GError *error;
    gboolean done;
    gboolean cancelled;
} ResolverLookup;

static ResolverLookup *
resolver_lookup_ref(ResolverLookup *lookup)
{
    g_atomic_ref_count_inc(&lookup->refs);
    return lookup;
}

static void
resolver_lookup_unref(gpointer user_data)
{
    ResolverLookup *lookup = user_data;

    if (!g_atomic_ref_count_dec(&lookup->refs))
        return;
    if (lookup->addresses != NULL)
        g_resolver_free_addresses(lookup->addresses);
    g_clear_error(&lookup->error);
    g_clear_object(&lookup->resolver);
    g_free(lookup->host);
    g_cond_clear(&lookup->completed_cond);
    g_mutex_clear(&lookup->mutex);
    g_free(lookup);
}

static gpointer
resolver_lookup_worker(gpointer user_data)
{
    ResolverLookup *lookup = user_data;
    GError *error = NULL;
    GList *addresses = NULL;
    gboolean should_resolve;

    g_mutex_lock(&lookup->mutex);
    should_resolve = !lookup->done;
    g_mutex_unlock(&lookup->mutex);
    if (should_resolve)
        addresses = g_resolver_lookup_by_name(lookup->resolver, lookup->host,
                                              NULL, &error);

    g_mutex_lock(&lookup->mutex);
    if (!lookup->done)
    {
        lookup->addresses = addresses;
        lookup->error = error;
        addresses = NULL;
        error = NULL;
        lookup->done = TRUE;
        g_cond_broadcast(&lookup->completed_cond);
    }
    g_mutex_unlock(&lookup->mutex);
    if (addresses != NULL)
        g_resolver_free_addresses(addresses);
    g_clear_error(&error);
    resolver_lookup_unref(lookup);
    return NULL;
}

static void
resolver_parent_cancelled(GCancellable *cancellable, gpointer user_data)
{
    ResolverLookup *lookup = user_data;

    (void)cancellable;
    g_mutex_lock(&lookup->mutex);
    if (!lookup->done)
    {
        lookup->cancelled = TRUE;
        lookup->done = TRUE;
        g_cond_broadcast(&lookup->completed_cond);
    }
    g_mutex_unlock(&lookup->mutex);
}

static gboolean
resolve_hostname_bounded(const gchar *host, guint attempt,
                         guint timeout_ms, GCancellable *cancellable,
                         GList **addresses, gboolean *timed_out,
                         GError **error)
{
    ResolverLookup *lookup = g_new0(ResolverLookup, 1);
    GThread *thread;
    gulong cancel_id = 0;
    gint64 deadline;
    gboolean success;

    *addresses = NULL;
    *timed_out = FALSE;
    (void)attempt;
    g_atomic_ref_count_init(&lookup->refs);
    g_mutex_init(&lookup->mutex);
    g_cond_init(&lookup->completed_cond);
    lookup->resolver = g_resolver_get_default();
    lookup->host = g_strdup(host);

#ifdef GPREDICT_TESTING
    if (resolver_test_hook != NULL &&
        resolver_test_hook(host, attempt, resolver_test_hook_data))
    {
        *timed_out = TRUE;
        resolver_lookup_unref(lookup);
        return FALSE;
    }
#endif

    if (cancellable != NULL)
        cancel_id = g_cancellable_connect(
            cancellable, G_CALLBACK(resolver_parent_cancelled),
            lookup, NULL);
    if (cancellable == NULL || !g_cancellable_is_cancelled(cancellable))
    {
        thread = g_thread_try_new("orbital-dns-resolver",
                                  resolver_lookup_worker,
                                  resolver_lookup_ref(lookup), error);
        if (thread == NULL)
        {
            resolver_lookup_unref(lookup);
            if (cancel_id != 0)
                g_cancellable_disconnect(cancellable, cancel_id);
            resolver_lookup_unref(lookup);
            return FALSE;
        }
        g_thread_unref(thread);
        deadline = g_get_monotonic_time() + (gint64) timeout_ms * 1000;
        g_mutex_lock(&lookup->mutex);
        while (!lookup->done &&
               g_cond_wait_until(&lookup->completed_cond, &lookup->mutex,
                                 deadline))
            ;
        if (!lookup->done)
        {
            lookup->done = TRUE;
            *timed_out = TRUE;
        }
        g_mutex_unlock(&lookup->mutex);
    }
    else
    {
        g_mutex_lock(&lookup->mutex);
        lookup->cancelled = TRUE;
        lookup->done = TRUE;
        g_mutex_unlock(&lookup->mutex);
    }

    if (cancel_id != 0)
        g_cancellable_disconnect(cancellable, cancel_id);

    g_mutex_lock(&lookup->mutex);
    if (lookup->addresses != NULL)
    {
        *addresses = lookup->addresses;
        lookup->addresses = NULL;
    }
    if (lookup->error != NULL)
        g_propagate_error(error, g_steal_pointer(&lookup->error));
    success = !*timed_out && !lookup->cancelled &&
        *addresses != NULL;
    g_mutex_unlock(&lookup->mutex);
    resolver_lookup_unref(lookup);
    if (!success && !*timed_out &&
        (cancellable == NULL || !g_cancellable_is_cancelled(cancellable)) &&
        error != NULL && *error == NULL)
        g_set_error_literal(error, G_RESOLVER_ERROR, G_RESOLVER_ERROR_INTERNAL,
                            "Hostname resolution returned no addresses");
    return success;
}

static struct curl_slist *
resolver_addresses_to_curl(const gchar *host, gint port, GList *addresses)
{
    GString *entry = g_string_new(NULL);
    GList *item;
    struct curl_slist *resolve = NULL;

    g_string_append_printf(entry, "%s:%d:", host, port);
    for (item = addresses; item != NULL; item = item->next)
    {
        gchar *ip = g_inet_address_to_string(G_INET_ADDRESS(item->data));

        if (item != addresses)
            g_string_append_c(entry, ',');
        if (g_inet_address_get_family(G_INET_ADDRESS(item->data)) ==
            G_SOCKET_FAMILY_IPV6)
            g_string_append_printf(entry, "[%s]", ip);
        else
            g_string_append(entry, ip);
        g_free(ip);
    }
    resolve = curl_slist_append(NULL, entry->str);
    g_string_free(entry, TRUE);
    return resolve;
}

static gchar *
proxy_environment_for_url(const gchar *url)
{
    GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    const gchar *scheme = uri != NULL ? g_uri_get_scheme(uri) : NULL;
    const gchar *proxy = NULL;
    gchar *variable = NULL;

    if (scheme != NULL)
    {
        variable = g_strdup_printf("%s_proxy", scheme);
        proxy = g_getenv(variable);
        if (proxy == NULL && g_ascii_strcasecmp(scheme, "http") != 0)
        {
            gchar *upper = g_ascii_strup(variable, -1);
            proxy = g_getenv(upper);
            g_free(upper);
        }
    }
#ifdef G_OS_WIN32
    else if (g_getenv("HTTP_PROXY") != NULL)
        proxy = g_getenv("HTTP_PROXY");
#endif
    if (proxy == NULL)
        proxy = g_getenv("all_proxy");
    if (proxy == NULL)
        proxy = g_getenv("ALL_PROXY");

    if (uri != NULL)
        g_uri_unref(uri);
    g_free(variable);
    return proxy != NULL && *proxy != '\0' ? g_strdup(proxy) : NULL;
}

static gboolean
no_proxy_matches(const gchar *host, gint port, const gchar *no_proxy)
{
    gchar **entries;
    guint i;
    gchar *ascii_host = g_hostname_to_ascii(host);
    gchar *lower_host = g_ascii_strdown(ascii_host != NULL ? ascii_host : host,
                                        -1);
    gboolean matches = FALSE;

    if (no_proxy == NULL || *no_proxy == '\0')
    {
        g_free(ascii_host);
        g_free(lower_host);
        return FALSE;
    }
    entries = g_strsplit(no_proxy, ",", -1);
    for (i = 0; entries[i] != NULL && !matches; i++)
    {
        gchar *entry = g_strstrip(entries[i]);
        gchar *entry_host = entry;
        gchar *port_separator = NULL;
        gint entry_port = -1;
        gchar *lower_entry;

        if (g_strcmp0(entry, "*") == 0)
        {
            matches = TRUE;
            continue;
        }
        if (*entry == '[')
        {
            gchar *close = strchr(entry, ']');
            if (close != NULL)
            {
                *close = '\0';
                entry_host = entry + 1;
                if (close[1] == ':' && g_ascii_isdigit(close[2]))
                    entry_port = (gint) g_ascii_strtoll(close + 2, NULL, 10);
            }
        }
        else
        {
            gchar *first_colon = strchr(entry, ':');
            gchar *last_colon = strrchr(entry, ':');
            if (first_colon != NULL && first_colon == last_colon &&
                g_ascii_isdigit(first_colon[1]))
            {
                port_separator = first_colon;
                entry_port = (gint) g_ascii_strtoll(first_colon + 1,
                                                     NULL, 10);
                *port_separator = '\0';
            }
        }
        if (entry_port >= 0 && entry_port != port)
            continue;
        if (g_str_has_prefix(entry_host, "*."))
            entry_host += 2;
        else if (entry_host[0] == '.')
            entry_host++;

        {
            GError *mask_error = NULL;
            GInetAddressMask *mask =
                g_inet_address_mask_new_from_string(entry_host, &mask_error);
            GInetAddress *address = g_inet_address_new_from_string(host);
            if (mask != NULL && address != NULL)
                matches = g_inet_address_mask_matches(mask, address);
            g_clear_object(&mask);
            g_clear_object(&address);
            g_clear_error(&mask_error);
        }
        if (matches)
            continue;

        lower_entry = g_ascii_strdown(entry_host, -1);
        if (g_strcmp0(lower_host, lower_entry) == 0 ||
            (strlen(lower_host) > strlen(lower_entry) &&
             g_str_has_suffix(lower_host, lower_entry) &&
             lower_host[strlen(lower_host) - strlen(lower_entry) - 1] == '.'))
            matches = TRUE;
        g_free(lower_entry);
    }
    g_strfreev(entries);
    g_free(ascii_host);
    g_free(lower_host);
    return matches;
}

static gboolean
prepare_curl_resolve(const gchar *url, guint attempt, guint timeout_ms,
                     GCancellable *cancellable,
                     struct curl_slist **resolve_entries,
                     gchar **proxy_url, gchar **no_proxy,
                     gchar **request_host, gint *request_port,
                     gboolean *request_is_https,
                     gboolean *dns_timed_out, GError **error)
{
    GUri *uri;
    const gchar *uri_host;
    const gchar *scheme;
    gchar *host;
    gboolean use_proxy;
    GList *addresses = NULL;
    gboolean success = TRUE;

    *resolve_entries = NULL;
    *proxy_url = proxy_environment_for_url(url);
    *no_proxy = g_strdup(g_getenv("no_proxy") != NULL ?
                         g_getenv("no_proxy") : g_getenv("NO_PROXY"));
    *request_host = NULL;
    *dns_timed_out = FALSE;
    uri = g_uri_parse(url, G_URI_FLAGS_NONE, error);
    if (uri == NULL)
        return FALSE;
    uri_host = g_uri_get_host(uri);
    scheme = g_uri_get_scheme(uri);
    if (uri_host == NULL || scheme == NULL ||
        (g_ascii_strcasecmp(scheme, "http") != 0 &&
         g_ascii_strcasecmp(scheme, "https") != 0))
    {
        g_set_error_literal(error, g_quark_from_static_string("orbital-source"),
                            1, "Orbital-data source URL must use HTTP or HTTPS");
        g_uri_unref(uri);
        return FALSE;
    }
    host = g_hostname_to_ascii(uri_host);
    if (host == NULL)
    {
        g_set_error_literal(error, g_quark_from_static_string("orbital-source"),
                            1, "Could not convert URL host to ASCII");
        g_uri_unref(uri);
        return FALSE;
    }
    *request_host = g_strdup(host);
    *request_is_https = g_ascii_strcasecmp(scheme, "https") == 0;
    *request_port = g_uri_get_port(uri);
    if (*request_port < 0)
        *request_port = *request_is_https ? 443 : 80;

    use_proxy = *proxy_url != NULL &&
        !no_proxy_matches(host, *request_port, *no_proxy);

    if (use_proxy)
    {
        gchar *proxy_parse_url = NULL;
        GUri *proxy_uri;
        const gchar *proxy_host;
        const gchar *proxy_scheme;
        gint proxy_port;

        if (g_uri_peek_scheme(*proxy_url) != NULL)
            proxy_parse_url = g_strdup(*proxy_url);
        else
            proxy_parse_url = g_strdup_printf("http://%s", *proxy_url);
        proxy_uri = g_uri_parse(proxy_parse_url, G_URI_FLAGS_NONE, error);
        g_free(proxy_parse_url);
        if (proxy_uri == NULL)
        {
            g_uri_unref(uri);
            g_free(host);
            return FALSE;
        }
        proxy_host = g_uri_get_host(proxy_uri);
        proxy_scheme = g_uri_get_scheme(proxy_uri);
        proxy_port = g_uri_get_port(proxy_uri);
        if (proxy_host == NULL)
        {
            g_set_error_literal(error,
                                g_quark_from_static_string("orbital-source"),
                                1, "Proxy URL has no host");
            success = FALSE;
        }
        else if (proxy_port < 0)
            proxy_port = proxy_scheme != NULL &&
                (g_ascii_strncasecmp(proxy_scheme, "https", 5) == 0) ?
                443 : g_ascii_strncasecmp(proxy_scheme, "socks", 5) == 0 ?
                1080 : 80;
        if (success && proxy_host != NULL &&
            !g_hostname_is_ip_address(proxy_host))
        {
            GList *proxy_addresses = NULL;
            gchar *proxy_ascii_host = g_hostname_to_ascii(proxy_host);
            if (!resolve_hostname_bounded(proxy_ascii_host, attempt,
                                          timeout_ms, cancellable,
                                          &proxy_addresses, dns_timed_out,
                                          error))
                success = FALSE;
            else
                *resolve_entries = resolver_addresses_to_curl(
                    proxy_ascii_host, proxy_port, proxy_addresses);
            if (proxy_addresses != NULL)
                g_resolver_free_addresses(proxy_addresses);
            g_free(proxy_ascii_host);
        }
        g_uri_unref(proxy_uri);
    }
    else if (!g_hostname_is_ip_address(host))
    {
        if (!resolve_hostname_bounded(host, attempt, timeout_ms, cancellable,
                                      &addresses, dns_timed_out, error))
            success = FALSE;
        else
            *resolve_entries = resolver_addresses_to_curl(host, *request_port,
                                                           addresses);
    }
    if (addresses != NULL)
        g_resolver_free_addresses(addresses);
    g_free(host);
    g_uri_unref(uri);
    return success;
}

static void
retry_delay(GCancellable *cancellable, guint delay_usec)
{
    while (delay_usec > 0 &&
           (cancellable == NULL || !g_cancellable_is_cancelled(cancellable)))
    {
        guint slice = MIN(delay_usec, 10000u);
        g_usleep(slice);
        delay_usec -= slice;
    }
}

gboolean
orbital_source_download_sync(const OrbitalSource *source,
                             GCancellable *cancellable,
                             OrbitalDownloadResult **output,
                             GError **error)
{
    CURL *curl;
    CURLcode res = CURLE_OK;
    CurlDownloadContext context = {0};
    struct curl_slist *headers = NULL;
    gchar *initial_url = NULL;
    gchar *request_host = NULL;
    gchar *primary_ip = NULL;
    gchar *last_resolver_error = NULL;
    glong http_status = 0;
    OrbitalDownloadResult *result = NULL;
    gboolean request_is_https = FALSE;
    gdouble connect_seconds = 0.0;
    gdouble appconnect_seconds = 0.0;
    gint64 operation_started;
    gint64 deadline;
    guint attempt;

    g_return_val_if_fail(source != NULL && output != NULL, FALSE);
    *output = NULL;
    if (source->url == NULL || *source->url == '\0')
    {
        g_set_error_literal(error, g_quark_from_static_string("orbital-source"),
                            1, "Orbital-data source URL is empty");
        return FALSE;
    }

    curl = curl_easy_init();
    if (curl == NULL)
    {
        g_set_error_literal(error, g_quark_from_static_string("orbital-source"),
                            1, "Could not initialize libcurl");
        return FALSE;
    }
    context.body = g_string_new(NULL);
    if (g_strcmp0(source->id, BUILTIN_CELESTRAK_ID) == 0)
        initial_url = g_strdup_printf(
            "https://celestrak.org/NORAD/elements/gp.php?"
            "GROUP=%s&FORMAT=json",
            source->group != NULL ? source->group : "active");
    else
        initial_url = g_strdup(source->url);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     ORBITAL_SOURCE_CONNECT_TIMEOUT_SECONDS * 1000L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                     ORBITAL_SOURCE_RESPONSE_TIMEOUT_SECONDS);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "gpredict/2.7.37");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, download_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, download_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &context);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, download_progress_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancellable);
    curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
    curl_easy_setopt(curl, CURLOPT_DEBUGFUNCTION, download_debug_cb);
    curl_easy_setopt(curl, CURLOPT_DEBUGDATA, &context);
    if (source->etag != NULL)
    {
        gchar *line = g_strdup_printf("If-None-Match: %s", source->etag);
        headers = curl_slist_append(headers, line);
        g_free(line);
    }
    if (source->last_modified != NULL)
    {
        gchar *line = g_strdup_printf("If-Modified-Since: %s",
                                      source->last_modified);
        headers = curl_slist_append(headers, line);
        g_free(line);
    }
    if (headers != NULL)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    operation_started = g_get_monotonic_time();
    deadline = operation_started +
        ORBITAL_SOURCE_TIMEOUT_SECONDS * G_USEC_PER_SEC;
    for (attempt = 0; ; attempt++)
    {
        context.dns_resolution_timed_out = FALSE;
        {
            gchar *current_url = g_strdup(initial_url);
            guint redirect_count = 0;

            while (TRUE)
            {
                gint64 now = g_get_monotonic_time();
                gint64 remaining = deadline - now;
                gint64 connect_deadline;
                gint64 connect_remaining;
                gint request_port = 0;
                guint resolver_timeout_ms;
                struct curl_slist *resolve_entries = NULL;
                gchar *proxy_url = NULL;
                gchar *no_proxy = NULL;
                gboolean dns_timed_out = FALSE;
                GError *resolve_error = NULL;

                if (remaining <= 0)
                {
                    res = CURLE_OPERATION_TIMEDOUT;
                    break;
                }
                resolver_timeout_ms = (guint) MIN(
                    ORBITAL_SOURCE_CONNECT_TIMEOUT_SECONDS * 1000L,
                    MAX(1, (remaining + 999) / 1000));
                connect_deadline = now +
                    (gint64) resolver_timeout_ms * 1000;
                g_clear_pointer(&request_host, g_free);
                if (!prepare_curl_resolve(
                        current_url, attempt, resolver_timeout_ms,
                        cancellable, &resolve_entries, &proxy_url,
                        &no_proxy, &request_host,
                        &request_port, &request_is_https, &dns_timed_out,
                        &resolve_error))
                {
                    context.dns_resolution_timed_out = dns_timed_out &&
                        remaining >=
                        ORBITAL_SOURCE_CONNECT_TIMEOUT_SECONDS * 1000L * 1000L;
                    g_clear_pointer(&last_resolver_error, g_free);
                    if (resolve_error != NULL)
                        last_resolver_error = g_strdup(resolve_error->message);
                    g_clear_error(&resolve_error);
                    res = dns_timed_out ? CURLE_OPERATION_TIMEDOUT :
                        cancellable != NULL &&
                        g_cancellable_is_cancelled(cancellable) ?
                        CURLE_ABORTED_BY_CALLBACK : CURLE_COULDNT_RESOLVE_HOST;
                    curl_slist_free_all(resolve_entries);
                    g_free(proxy_url);
                    g_free(no_proxy);
                    break;
                }
                g_clear_error(&resolve_error);
                connect_seconds = 0.0;
                appconnect_seconds = 0.0;
                g_clear_pointer(&primary_ip, g_free);
                remaining = deadline - g_get_monotonic_time();
                connect_remaining = connect_deadline - g_get_monotonic_time();
                if (remaining <= 0 || connect_remaining <= 0)
                {
                    context.dns_resolution_timed_out =
                        remaining > 0 && connect_remaining <= 0;
                    res = CURLE_OPERATION_TIMEDOUT;
                    curl_slist_free_all(resolve_entries);
                    g_free(proxy_url);
                    g_free(no_proxy);
                    break;
                }

                context.tcp_connected = FALSE;
                context.tls_started = FALSE;
                curl_easy_setopt(curl, CURLOPT_URL, current_url);
                curl_easy_setopt(curl, CURLOPT_PROXY,
                                 proxy_url != NULL ? proxy_url : "");
                curl_easy_setopt(curl, CURLOPT_NOPROXY, no_proxy);
                curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve_entries);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                                 (long) MAX(1, (remaining + 999) / 1000));
                curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                                 (long) MAX(1, (connect_remaining + 999) /
                                            1000));
                http_status = 0;
                res = curl_easy_perform(curl);
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
                curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME, &connect_seconds);
                curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME,
                                  &appconnect_seconds);
                {
                    char *connected_ip = NULL;
                    curl_easy_getinfo(curl, CURLINFO_PRIMARY_IP, &connected_ip);
                    g_free(primary_ip);
                    primary_ip = connected_ip != NULL ?
                        g_strdup(connected_ip) : NULL;
                }
                curl_easy_setopt(curl, CURLOPT_RESOLVE, NULL);
                curl_slist_free_all(resolve_entries);
                g_free(proxy_url);
                g_free(no_proxy);

                if (res != CURLE_OK ||
                    !(http_status == 301 || http_status == 302 ||
                      http_status == 303 || http_status == 307 ||
                      http_status == 308) || context.location == NULL)
                    break;
                if (redirect_count >= 10)
                {
                    res = CURLE_TOO_MANY_REDIRECTS;
                    break;
                }
                {
                    GError *redirect_error = NULL;
                    gchar *next_url = g_uri_resolve_relative(
                        current_url, context.location, G_URI_FLAGS_NONE,
                        &redirect_error);
                    if (next_url == NULL)
                    {
                        g_clear_pointer(&last_resolver_error, g_free);
                        last_resolver_error = g_strdup(
                            redirect_error != NULL ? redirect_error->message :
                            "Invalid redirect URL");
                        g_clear_error(&redirect_error);
                        res = CURLE_URL_MALFORMAT;
                        break;
                    }
                    g_free(current_url);
                    current_url = next_url;
                }
                redirect_count++;
                g_string_truncate(context.body, 0);
                g_clear_pointer(&context.content_type, g_free);
                g_clear_pointer(&context.etag, g_free);
                g_clear_pointer(&context.last_modified, g_free);
                g_clear_pointer(&context.location, g_free);
            }
            g_free(current_url);
        }

        if (attempt >= 2 ||
            context.dns_resolution_timed_out ||
            (cancellable != NULL && g_cancellable_is_cancelled(cancellable)) ||
            (res == CURLE_OK && http_status >= 200 && http_status < 300) ||
            (res == CURLE_OK && http_status == 304) ||
            (res == CURLE_OK && http_status >= 400 && http_status < 500))
            break;

        g_string_truncate(context.body, 0);
        g_clear_pointer(&context.content_type, g_free);
        g_clear_pointer(&context.etag, g_free);
        g_clear_pointer(&context.last_modified, g_free);
        g_clear_pointer(&context.location, g_free);
        retry_delay(cancellable, (guint) (100000u << attempt));
        if (cancellable != NULL && g_cancellable_is_cancelled(cancellable))
        {
            res = CURLE_ABORTED_BY_CALLBACK;
            break;
        }
    }

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK)
    {
        if (cancellable != NULL && g_cancellable_is_cancelled(cancellable))
            g_set_error_literal(error,
                                g_quark_from_static_string("orbital-source"),
                                2, "Download cancelled");
        else if (res == CURLE_OPERATION_TIMEDOUT)
        {
            const gchar *phase = "overall operation";

            if (context.dns_resolution_timed_out)
                phase = "DNS resolution";
            else if (request_is_https && appconnect_seconds == 0.0 &&
                (context.tls_started || context.tcp_connected ||
                 (primary_ip != NULL && *primary_ip != '\0')))
                phase = "TLS handshake";
            else if (connect_seconds == 0.0 && !context.tcp_connected)
                phase = "TCP connection";
            else if (request_is_https && appconnect_seconds == 0.0)
                phase = "TLS handshake";
            else if (g_get_monotonic_time() - operation_started <
                     ORBITAL_SOURCE_TIMEOUT_SECONDS * G_USEC_PER_SEC)
                phase = "response";

            g_set_error(error, g_quark_from_static_string("orbital-source"),
                        2, "Download %s timeout: %s", phase,
                        curl_easy_strerror(res));
        }
        else if (res == CURLE_COULDNT_RESOLVE_HOST &&
                 last_resolver_error != NULL)
            g_set_error(error, g_quark_from_static_string("orbital-source"), 2,
                        "Download DNS resolution failed: %s",
                        last_resolver_error);
        else if (res == CURLE_URL_MALFORMAT &&
                 last_resolver_error != NULL)
            g_set_error(error, g_quark_from_static_string("orbital-source"), 2,
                        "Download redirect failed: %s", last_resolver_error);
        else
            g_set_error(error, g_quark_from_static_string("orbital-source"), 2,
                        "Download failed: %s", curl_easy_strerror(res));
        g_string_free(context.body, TRUE);
        g_free(context.content_type);
        g_free(context.etag);
        g_free(context.last_modified);
        g_free(context.location);
        g_free(request_host);
        g_free(primary_ip);
        g_free(initial_url);
        g_free(last_resolver_error);
        return FALSE;
    }
    if (http_status == 304)
    {
        result = g_new0(OrbitalDownloadResult, 1);
        result->http_status = http_status;
        result->not_modified = TRUE;
        result->content_type = context.content_type;
        result->etag = context.etag;
        result->last_modified = context.last_modified;
        g_string_free(context.body, TRUE);
        g_free(context.location);
        g_free(request_host);
        g_free(primary_ip);
        g_free(initial_url);
        g_free(last_resolver_error);
        *output = result;
        return TRUE;
    }
    if (http_status < 200 || http_status >= 300)
    {
        g_set_error(error, g_quark_from_static_string("orbital-source"), 3,
                    "HTTP status %ld", http_status);
        g_string_free(context.body, TRUE);
        g_free(context.content_type);
        g_free(context.etag);
        g_free(context.last_modified);
        g_free(context.location);
        g_free(request_host);
        g_free(primary_ip);
        g_free(initial_url);
        g_free(last_resolver_error);
        return FALSE;
    }
    if (context.body->len == 0)
    {
        g_set_error_literal(error, g_quark_from_static_string("orbital-source"),
                            4, "Provider returned an empty response");
        g_string_free(context.body, TRUE);
        g_free(context.content_type);
        g_free(context.etag);
        g_free(context.last_modified);
        g_free(context.location);
        g_free(request_host);
        g_free(primary_ip);
        g_free(initial_url);
        g_free(last_resolver_error);
        return FALSE;
    }
    if (context.content_type != NULL)
    {
        gchar *media_type = g_ascii_strdown(context.content_type, -1);
        gchar *separator = strchr(media_type, ';');

        if (separator != NULL)
            *separator = '\0';
        g_strstrip(media_type);
        if (g_strcmp0(media_type, "text/html") == 0 ||
            g_strcmp0(media_type, "application/xhtml+xml") == 0)
        {
            g_set_error(error, g_quark_from_static_string("orbital-source"),
                        5, "Unexpected response content type: %s",
                        context.content_type);
            g_free(media_type);
            g_string_free(context.body, TRUE);
            g_free(context.content_type);
            g_free(context.etag);
            g_free(context.last_modified);
            g_free(context.location);
            g_free(request_host);
            g_free(primary_ip);
            g_free(initial_url);
            g_free(last_resolver_error);
            return FALSE;
        }
        g_free(media_type);
    }

    result = g_new0(OrbitalDownloadResult, 1);
    result->body = g_string_free(context.body, FALSE);
    result->body_length = strlen(result->body);
    result->content_type = context.content_type;
    result->etag = context.etag;
    result->last_modified = context.last_modified;
    result->http_status = http_status;
    g_free(context.location);
    g_free(request_host);
    g_free(primary_ip);
    g_free(initial_url);
    g_free(last_resolver_error);
    *output = result;
    return TRUE;
}

typedef struct
{
    OrbitalSource *source;
} OrbitalDownloadTaskData;

static void
download_task_data_free(gpointer data)
{
    OrbitalDownloadTaskData *task_data = data;
    orbital_source_free(task_data->source);
    g_free(task_data);
}

static void
download_worker(GTask *task, gpointer source_object,
                gpointer task_data, GCancellable *cancellable)
{
    OrbitalDownloadTaskData *data = task_data;
    OrbitalDownloadResult *result = NULL;
    GError *error = NULL;
    (void)source_object;

    if (!orbital_source_download_sync(data->source, cancellable, &result, &error))
    {
        g_task_return_error(task, error);
        return;
    }
    g_task_return_pointer(task, result,
                          (GDestroyNotify) orbital_download_result_free);
}

void
orbital_source_download_async(const OrbitalSource *source,
                              GCancellable *cancellable,
                              GAsyncReadyCallback callback,
                              gpointer callback_data)
{
    GTask *task;
    OrbitalDownloadTaskData *task_data = g_new0(OrbitalDownloadTaskData, 1);

    task_data->source = g_new0(OrbitalSource, 1);
    *task_data->source = *source;
    task_data->source->id = g_strdup(source->id);
    task_data->source->name = g_strdup(source->name);
    task_data->source->url = g_strdup(source->url);
    task_data->source->format = g_strdup(source->format);
    task_data->source->etag = g_strdup(source->etag);
    task_data->source->last_modified = g_strdup(source->last_modified);
    task_data->source->last_attempt = g_strdup(source->last_attempt);
    task_data->source->last_success = g_strdup(source->last_success);
    task_data->source->last_error = g_strdup(source->last_error);
    task_data->source->group = g_strdup(source->group);

    task = g_task_new(NULL, cancellable, callback, callback_data);
    g_task_set_task_data(task, task_data, download_task_data_free);
    g_task_run_in_thread(task, download_worker);
    g_object_unref(task);
}

OrbitalDownloadResult *
orbital_source_download_finish(GAsyncResult *result, GError **error)
{
    return g_task_propagate_pointer(G_TASK(result), error);
}
