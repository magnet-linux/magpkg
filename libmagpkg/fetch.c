#include "internal.h"
#include <curl/curl.h>

typedef struct {
    sha256_ctx sha;
    int fd;
    Build *build;
} Download;
static size_t receive(char *data, size_t width, size_t count, void *arg)
{
    Download *d = arg;
    size_t n = count * width;
    if (mp_cancelled(d->build) < 0 || mp_write_all(d->fd, data, n) < 0)
        return 0;
    rhash_sha256_update(&d->sha, (unsigned char *)data, n);
    return n;
}
static int progress(void *arg, curl_off_t total, curl_off_t now, curl_off_t upload, curl_off_t sent)
{
    (void)total;
    (void)now;
    (void)upload;
    (void)sent;
    return mp_cancelled(arg) < 0;
}
static int download(const Fetch *f, Claim *claim, Build *b)
{
    CURL *curl = curl_easy_init();
    if (!curl)
        return mp_fail(b->err, "initialize HTTP client");
    Download d = {.fd = claim->tempfd, .build = b};
    char reason[CURL_ERROR_SIZE] = "no URLs provided";
    int rc = -1;
#define OPT(key, value)                                                                            \
    do {                                                                                           \
        CURLcode e = curl_easy_setopt(curl, key, value);                                           \
        if (e != CURLE_OK) {                                                                       \
            mp_fail(b->err, "%s: %s", #key, curl_easy_strerror(e));                                \
            goto done;                                                                             \
        }                                                                                          \
    } while (0)
    OPT(CURLOPT_PROTOCOLS_STR, "http,https");
    OPT(CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    OPT(CURLOPT_FOLLOWLOCATION, 1L);
    OPT(CURLOPT_MAXREDIRS, 10L);
    OPT(CURLOPT_FAILONERROR, 1L);
    OPT(CURLOPT_NOSIGNAL, 1L);
    OPT(CURLOPT_CONNECTTIMEOUT, 30L);
    OPT(CURLOPT_WRITEFUNCTION, receive);
    OPT(CURLOPT_WRITEDATA, &d);
    OPT(CURLOPT_XFERINFOFUNCTION, progress);
    OPT(CURLOPT_XFERINFODATA, b);
    OPT(CURLOPT_NOPROGRESS, 0L);
    OPT(CURLOPT_ERRORBUFFER, reason);
    for (size_t i = 0; i < f->urls_len; i++) {
        if (mp_cancelled(b) < 0)
            goto done;
        if (ftruncate(d.fd, 0) < 0 || lseek(d.fd, 0, SEEK_SET) < 0) {
            mp_syserr(b->err, claim->temp);
            goto done;
        }
        rhash_sha256_init(&d.sha);
        if (!strncmp(f->urls[i], "~/", 2)) {
            const char *home = getenv("HOME");
            char path[PATH_MAX];
            if (!home || *home != '/' ||
                mp_pathf(path, b->err, "%s/%s", home, f->urls[i] + 2) < 0) {
                snprintf(reason, sizeof reason, "cannot resolve local source under HOME");
                continue;
            }
            int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
            struct stat st;
            if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
                if (fd >= 0)
                    close(fd);
                snprintf(reason, sizeof reason, "cannot open local source %s", f->urls[i]);
                continue;
            }
            unsigned char buf[65536];
            ssize_t n;
            while ((n = read(fd, buf, sizeof buf)) > 0)
                if (receive((char *)buf, 1, (size_t)n, &d) != (size_t)n)
                    break;
            close(fd);
            if (mp_cancelled(b) < 0)
                goto done;
            if (n != 0) {
                snprintf(reason, sizeof reason, "cannot copy local source");
                continue;
            }
        } else {
            OPT(CURLOPT_URL, f->urls[i]);
            reason[0] = 0;
            CURLcode e = curl_easy_perform(curl);
            if (mp_cancelled(b) < 0)
                goto done;
            if (e != CURLE_OK) {
                if (!*reason)
                    snprintf(reason, sizeof reason, "%s", curl_easy_strerror(e));
                continue;
            }
            long status = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
            if (status < 200 || status >= 300) {
                snprintf(reason, sizeof reason, "HTTP status %ld", status);
                continue;
            }
        }
        char hash[65];
        mp_hash_hex(&d.sha, hash);
        if (strcmp(hash, f->digest)) {
            snprintf(reason, sizeof reason, "SHA-256 mismatch (got %s)", hash);
            continue;
        }
        rc = 0;
        break;
    }
    if (rc < 0)
        mp_fail(b->err, "fetch %s: %s", f->filename, reason);
done:
    curl_easy_cleanup(curl);
    return rc;
#undef OPT
}
int mp_ensure_fetch(MpStore *s, const Fetch *f, Build *b)
{
    Claim claim;
    int rc = mp_store_claim(s, SOURCE, f->digest, f->filename, &claim, b);
    if (rc > 0)
        mp_build_phase(b, MP_BUILD_SOURCE_CACHED, f->filename);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    mp_build_phase(b, MP_BUILD_FETCH, f->filename);
    if (download(f, &claim, b) < 0) {
        mp_store_abort(&claim);
        return -1;
    }
    return mp_store_publish(&claim, b);
}
