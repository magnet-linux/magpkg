#include "http.h"

static int progress(void *arg, curl_off_t total, curl_off_t now, curl_off_t upload, curl_off_t sent)
{
    (void)total;
    (void)now;
    (void)upload;
    (void)sent;
    const volatile sig_atomic_t *cancel = arg;
    return cancel && *cancel;
}

CURLcode mp_http_configure(CURL *curl, const volatile sig_atomic_t *cancel, bool follow)
{
    CURLcode rc;
#define SET(option, value) do { \
    rc = curl_easy_setopt(curl, option, value); \
    if (rc != CURLE_OK) return rc; \
} while (0)
    SET(CURLOPT_PROTOCOLS_STR, "http,https");
    SET(CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    SET(CURLOPT_FOLLOWLOCATION, (long)follow);
    SET(CURLOPT_MAXREDIRS, (long)MP_HTTP_MAX_REDIRECTS);
    SET(CURLOPT_FAILONERROR, 1L);
    SET(CURLOPT_NOSIGNAL, 1L);
    SET(CURLOPT_CONNECTTIMEOUT, 30L);
    SET(CURLOPT_XFERINFOFUNCTION, progress);
    SET(CURLOPT_XFERINFODATA, (void *)cancel);
    SET(CURLOPT_NOPROGRESS, 0L);
#undef SET
    return CURLE_OK;
}
