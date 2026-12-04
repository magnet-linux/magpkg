#ifndef MP_INTERNAL_H
#define MP_INTERNAL_H
#include "magpkg.h"
#include "sha256.h"
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <locale.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>

typedef struct {
    char *filename, *digest, **urls;
    size_t urls_len;
} Fetch;
typedef struct Package Package;
typedef struct {
    Package **items;
    size_t len;
} Packages;
struct Package {
    char *name, *script;
    char hash[65];
    Packages run, build;
    Fetch *fetch;
    size_t fetch_len, index, artifact_index;
    const JsonnetNode *source;
};
struct MpRecipe {
    Packages all, roots;
    bool root_array;
};
struct MpStore {
    char *root;
};
typedef enum { SOURCE, PACKAGE } ObjectKind;
typedef struct {
    int lockfd, tempfd, dirfd;
    char path[PATH_MAX], temp[PATH_MAX];
} Claim;
typedef struct {
    const MpBuildOptions *options;
    MpError *err;
    const Package *package;
    uint64_t started_ms;
    MpBuildPhase phase;
    const char *detail;
} Build;
void mp_build_phase(Build *b, MpBuildPhase phase, const char *detail);
int mp_fail(MpError *err, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int mp_syserr(MpError *err, const char *action);
int mp_pathf(char path[PATH_MAX], MpError *err, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
int mp_cancelled(Build *b);
int mp_write_all(int fd, const void *data, size_t size);
void mp_hash_hex(sha256_ctx *ctx, char out[65]);
int mp_store_path(MpStore *s, ObjectKind kind, const char *hash, char path[PATH_MAX], MpError *err);
int mp_present(const char *path, MpError *err);
/* Returns 1 for an existing object, 0 for a writable claim, -1 on failure. */
int mp_store_claim(MpStore *s, ObjectKind kind, const char *hash, const char *filename,
                   Claim *c, Build *b);
int mp_store_publish(Claim *c, Build *b);
void mp_store_abort(Claim *c);
int mp_ensure_fetch(MpStore *s, const Fetch *f, Build *b);
typedef struct {
    locale_t utf8, previous;
} ArchiveLocale;
int mp_archive_locale(ArchiveLocale *scope, MpError *err);
void mp_restore_locale(ArchiveLocale *scope);
int mp_unpack(const char *file, const char *dest, bool build_root, Build *b);
int mp_pack(const char *dir, int fd, Build *b);
int mp_install_root(MpStore *store, const MpRecipe *recipe, const char *root,
                    const MpInstallOptions *options, bool try_lock, MpError *err);
int mp_namespace_ids(uid_t uid, gid_t gid, bool root_user);
int mp_drop_capabilities(void);
int mp_venv_check(const char *dir, MpError *err);
int mp_run_script(const char *root, const char *script, Build *b);
int mp_wait_for(pid_t pid, Build *b, const char *operation);
int mp_remove_tree(const char *path, MpError *err);
#endif
