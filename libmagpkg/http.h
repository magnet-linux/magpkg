#ifndef MP_HTTP_H
#define MP_HTTP_H
#include <curl/curl.h>
#include <signal.h>
#include <stdbool.h>

#define MP_HTTP_MAX_REDIRECTS 10
CURLcode mp_http_configure(CURL *curl, const volatile sig_atomic_t *cancel, bool follow);
#endif
