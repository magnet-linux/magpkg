#include "evaluate.h"
#include "http.h"
#include <libjsonnet.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct RemoteFile RemoteFile;
struct RemoteFile {
    char *url, *redirect, *bytes;
    size_t size;
    RemoteFile *next;
};

typedef struct {
    CURL *curl;
    RemoteFile *files;
    const volatile sig_atomic_t *cancel;
} Imports;

static char *message(const char *format, ...) __attribute__((format(printf, 1, 2)));
static char *message(const char *format, ...)
{
    char *result;
    va_list args;
    va_start(args, format);
    int n = vasprintf(&result, format, args);
    va_end(args);
    return n < 0 ? NULL : result;
}

static bool http_url(const char *url)
{
    return !strncasecmp(url, "https://", 8) || !strncasecmp(url, "http://", 7);
}

/* Keep the query as part of the resource identity. Fragments aren't sent in HTTP requests. */
static char *resolve_url(const char *from, const char *rel, char **error)
{
    CURLU *parts = curl_url();
    char *url = NULL;
    CURLUcode rc = parts ? CURLUE_OK : CURLUE_OUT_OF_MEMORY;
    if (!rc && http_url(from))
        rc = curl_url_set(parts, CURLUPART_URL, from, 0);
    if (!rc)
        rc = curl_url_set(parts, CURLUPART_URL, rel, 0);
    if (!rc)
        rc = curl_url_set(parts, CURLUPART_FRAGMENT, NULL, 0);
    if (!rc)
        rc = curl_url_get(parts, CURLUPART_URL, &url, CURLU_NO_DEFAULT_PORT);
    curl_url_cleanup(parts);
    if (rc)
        *error = message("resolving %s from %s: %s", rel, from, curl_url_strerror(rc));
    else if (!http_url(url)) {
        *error = message("unsupported import URL: %s", url);
        curl_free(url);
        url = NULL;
    }
    return url;
}

static int download(Imports *imports, RemoteFile *file, char **error)
{
    if (!imports->curl) {
        imports->curl = curl_easy_init();
        CURLcode rc = imports->curl ? mp_http_configure(imports->curl, imports->cancel, false)
                                    : CURLE_FAILED_INIT;
        if (rc != CURLE_OK) {
            *error = message("configure HTTP client: %s", curl_easy_strerror(rc));
            return -1;
        }
    }
    FILE *stream = open_memstream(&file->bytes, &file->size);
    if (!stream) {
        *error = strdup("cannot allocate import buffer");
        return -1;
    }
    CURL *curl = imports->curl;
    CURLcode rc = curl_easy_setopt(curl, CURLOPT_URL, file->url);
    if (!rc)
        rc = curl_easy_setopt(curl, CURLOPT_WRITEDATA, stream);
    if (!rc)
        rc = curl_easy_perform(curl);
    if (fclose(stream) && !rc)
        rc = CURLE_WRITE_ERROR;
    long status = 0;
    if (!rc || rc == CURLE_HTTP_RETURNED_ERROR)
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (rc && rc != CURLE_HTTP_RETURNED_ERROR) {
        *error = message("%s: %s", file->url, curl_easy_strerror(rc));
        return -1;
    }
    if (status >= 200 && status < 300)
        return 0;
    char *location = NULL;
    if (status >= 300 && status < 400)
        curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &location);
    if (location) {
        file->redirect = resolve_url(file->url, location, error);
        free(file->bytes);
        file->bytes = NULL;
        return file->redirect ? 0 : -1;
    }
    *error = message("%s: HTTP status %ld", file->url, status);
    return -1;
}

/* Redirects are cached too, so two import sites reaching the same resource
   see one response even if one of them used a redirect alias. */
static int import_file(void *context, const char *from, const char *rel,
                       char **found, char **buf, size_t *len)
{
    if (!http_url(from) && !http_url(rel))
        return JSONNET_IMPORT_LOCAL;
    Imports *imports = context;
    char *requested = resolve_url(from, rel, buf);
    const char *url = requested;
    for (unsigned hops = 0; url; hops++) {
        if (imports->cancel && *imports->cancel) {
            *buf = strdup("import cancelled");
            break;
        }
        if (hops > MP_HTTP_MAX_REDIRECTS) {
            *buf = message("too many redirects importing %s", requested);
            break;
        }
        RemoteFile *file = imports->files;
        while (file && strcmp(file->url, url))
            file = file->next;
        if (!file) {
            file = calloc(1, sizeof *file);
            if (!file || !(file->url = strdup(url))) {
                free(file);
                *buf = strdup("cannot allocate remote import");
                break;
            }
            file->next = imports->files;
            imports->files = file;
            if (download(imports, file, buf) < 0)
                break;
        }
        if (file->redirect) {
            url = file->redirect;
            continue;
        }
        *found = jsonnet_realloc(NULL, NULL, strlen(file->url) + 1);
        strcpy(*found, file->url);
        *len = file->size;
        *buf = jsonnet_realloc(NULL, NULL, *len);
        if (*len)
            memcpy(*buf, file->bytes, *len);
        curl_free(requested);
        return 0;
    }
    curl_free(requested);
    *len = *buf ? strlen(*buf) : 0;
    return 1;
}

JsonnetGraph *evaluate_manifest(const char *file, const char *expr,
                                const volatile sig_atomic_t *cancel, char **error)
{
    Imports imports = {.cancel = cancel};
    struct JsonnetVm *vm = jsonnet_make();
    jsonnet_import_callback_from_file(vm, import_file, &imports);
    JsonnetGraph *graph = file ? jsonnet_evaluate_file_graph(vm, file, 0, error)
        : jsonnet_evaluate_snippet_graph(vm, "<cmdline>", (JsonnetStringView){expr, strlen(expr)},
                                         0, error);
    jsonnet_destroy(vm);
    curl_easy_cleanup(imports.curl);
    while (imports.files) {
        RemoteFile *file = imports.files;
        imports.files = file->next;
        free(file->url);
        curl_free(file->redirect);
        free(file->bytes);
        free(file);
    }
    return graph;
}
