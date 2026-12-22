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

static gboolean
url_is_https(const gchar *url)
{
    return url != NULL && g_ascii_strncasecmp(url, "https://", 8) == 0;
}

static gboolean
url_has_ip_host(const gchar *url)
{
    GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    gboolean is_ip = uri != NULL &&
        g_hostname_is_ip_address(g_uri_get_host(uri));

    if (uri != NULL)
        g_uri_unref(uri);
    return is_ip;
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
    CURLcode res;
    CurlDownloadContext context = {0};
    struct curl_slist *headers = NULL;
    glong http_status = 0;
    OrbitalDownloadResult *result;
    gchar *effective_url = NULL;
    gboolean request_is_https;
    gboolean request_host_is_ip;
    gdouble name_lookup_seconds = 0.0;
    gdouble connect_seconds = 0.0;
    gdouble appconnect_seconds = 0.0;
    gint64 operation_started;
    gint64 deadline;
    char *primary_ip = NULL;
    gchar *request_host = NULL;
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
    {
        effective_url = g_strdup_printf(
            "https://celestrak.org/NORAD/elements/gp.php?"
            "GROUP=%s&FORMAT=json",
            source->group != NULL ? source->group : "active");
        curl_easy_setopt(curl, CURLOPT_URL, effective_url);
    }
    else
        curl_easy_setopt(curl, CURLOPT_URL, source->url);
    {
        const gchar *request_url = effective_url != NULL ?
            effective_url : source->url;
        GUri *uri = g_uri_parse(request_url, G_URI_FLAGS_NONE, NULL);

        request_is_https = url_is_https(request_url);
        request_host_is_ip = url_has_ip_host(request_url);
        if (uri != NULL)
        {
            request_host = g_strdup(g_uri_get_host(uri));
            g_uri_unref(uri);
        }
    }
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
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
        gint64 remaining = deadline - g_get_monotonic_time();
        long remaining_ms;

        if (remaining <= 0)
        {
            res = CURLE_OPERATION_TIMEDOUT;
            break;
        }
        remaining_ms = (long) MAX(1, (remaining + 999) / 1000);
        context.tcp_connected = FALSE;
        context.tls_started = FALSE;
        context.dns_resolution_timed_out = FALSE;
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, remaining_ms);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                         MIN(remaining_ms,
                             ORBITAL_SOURCE_CONNECT_TIMEOUT_SECONDS * 1000L));
#ifdef GPREDICT_TESTING
        if (!request_host_is_ip && resolver_test_hook != NULL &&
            resolver_test_hook(request_host, attempt,
                              resolver_test_hook_data))
        {
            context.dns_resolution_timed_out = TRUE;
            res = CURLE_OPERATION_TIMEDOUT;
        }
        else
#endif
            res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        if (attempt >= 2 ||
            (cancellable != NULL && g_cancellable_is_cancelled(cancellable)) ||
            (res == CURLE_OK && http_status >= 200 && http_status < 300) ||
            (res == CURLE_OK && http_status == 304) ||
            (res == CURLE_OK && http_status >= 400 && http_status < 500))
            break;

        g_string_truncate(context.body, 0);
        g_clear_pointer(&context.content_type, g_free);
        g_clear_pointer(&context.etag, g_free);
        g_clear_pointer(&context.last_modified, g_free);
        retry_delay(cancellable, (guint) (100000u << attempt));
        if (cancellable != NULL && g_cancellable_is_cancelled(cancellable))
        {
            res = CURLE_ABORTED_BY_CALLBACK;
            break;
        }
    }
    curl_easy_getinfo(curl, CURLINFO_NAMELOOKUP_TIME, &name_lookup_seconds);
    curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME, &connect_seconds);
    curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME, &appconnect_seconds);
    curl_easy_getinfo(curl, CURLINFO_PRIMARY_IP, &primary_ip);
    g_free(effective_url);
    effective_url = NULL;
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
                phase = (name_lookup_seconds > 0.0 || request_host_is_ip) ?
                    "TCP connection" : "DNS resolution";
            else if (request_is_https && appconnect_seconds == 0.0)
                phase = "TLS handshake";
            else if (g_get_monotonic_time() - operation_started <
                     ORBITAL_SOURCE_TIMEOUT_SECONDS * G_USEC_PER_SEC)
                phase = "response";

            g_set_error(error, g_quark_from_static_string("orbital-source"),
                        2, "Download %s timeout: %s", phase,
                        curl_easy_strerror(res));
        }
        else
            g_set_error(error, g_quark_from_static_string("orbital-source"), 2,
                        "Download failed: %s", curl_easy_strerror(res));
        g_string_free(context.body, TRUE);
        g_free(context.content_type);
        g_free(context.etag);
        g_free(context.last_modified);
        g_free(request_host);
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
        g_free(request_host);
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
        g_free(request_host);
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
        g_free(request_host);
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
            g_free(request_host);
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
    g_free(request_host);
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
