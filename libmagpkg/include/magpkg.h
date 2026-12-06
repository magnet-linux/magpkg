#ifndef MAGPKG_H
#define MAGPKG_H
#include <libjsonnet_graph.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MpStore MpStore;
typedef struct MpRecipe MpRecipe;
typedef struct {
    char message[1024];
} MpError;
typedef enum {
    MP_BUILD_STORE, MP_BUILD_FETCH, MP_BUILD_SOURCE_CACHED,
    MP_BUILD_WAIT_SOURCE, MP_BUILD_WAIT_PACKAGE, MP_BUILD_PREPARE,
    MP_BUILD_RUN, MP_BUILD_PACK, MP_BUILD_CLEANUP, MP_BUILD_PUBLISH,
    MP_BUILD_BUILT, MP_BUILD_CACHED, MP_BUILD_COMPLETE
} MpBuildPhase;
typedef struct {
    MpBuildPhase phase;
    /* name and hash identify the package. Both are NULL on MP_BUILD_COMPLETE. */
    const char *name, *hash;
    const char *detail; /* Source filename or built-in recipe name, when applicable. */
    const char *error;  /* Set on failure, with phase identifying the failed operation. */
    uint64_t elapsed_ms; /* Package time excluding dependencies, or total on completion. */
} MpBuildProgress;
typedef struct {
    unsigned parallelism;
    const volatile sig_atomic_t *cancel;
    /* Strings are borrowed for the duration of the callback. */
    void (*artifact)(void *data, const char *status, const char *name, const char *hash,
                     const char *path);
    void *data;
    /* Called synchronously. The event and its strings are borrowed during the call. */
    void (*progress)(void *data, const MpBuildProgress *event);
    /* Send child recipe stdout to stderr (enabled automatically for exports). */
    int recipe_stdout_to_stderr;
} MpBuildOptions;

typedef enum { MP_EXPORT_TAR, MP_EXPORT_GZIP, MP_EXPORT_ZSTD } MpExportFormat;
/* Write the roots and their runtime dependencies. "-" streams to stdout.
   Named outputs are published atomically and must not already exist. */
int mp_export(MpStore *store, const MpRecipe *recipe, const char *output, MpExportFormat format,
              const MpBuildOptions *options, MpError *error);

typedef struct {
    int dry_run;
    const volatile sig_atomic_t *cancel;
    /* Called for each eligible path, after deletion or during a dry run. */
    void (*entry)(void *data, const char *path);
    void *data;
} MpCleanOptions;

typedef struct {
    MpBuildOptions build;
    int dry_run;
    void (*change)(void *data, const char *action, const char *path);
    void *data;
} MpInstallOptions;
/* Reconcile an array recipe and its runtime closure in an explicit root.
   dry_run may realize store artifacts. change receives borrowed path/action
   strings during preflight. Pass NULL options to use defaults. */
int mp_install(MpStore *store, const MpRecipe *recipe, const char *root,
               const MpInstallOptions *options, MpError *error);

/* Create or reconcile an explicit development environment. */
int mp_venv(MpStore *store, const MpRecipe *recipe, const char *directory,
            const MpInstallOptions *options, MpError *error);
typedef struct {
    const char *path;
    int writable;
} MpVenvMount;
/* Return the command's shell exit status, or -1 on a launcher error. */
int mp_venv_run(const char *directory, const MpVenvMount *mounts, size_t count,
                char *const argv[], MpError *error);

/* Operations return 0 on success, -1 on error. Supply a writable MpError.
   The initial implementation supports single-threaded callers on Linux. */
int mp_store_init(const char *root, MpError *error);
int mp_store_open(const char *root, MpStore **out, MpError *error);
int mp_store_clean(MpStore *store, const MpCleanOptions *options, MpError *error);
void mp_store_close(MpStore *store);
const char *mp_store_root(const MpStore *store);
/* The converted recipe owns its data and outlives the Jsonnet graph. */
int mp_recipe_from_graph(const JsonnetGraph *graph, MpRecipe **out, MpError *error);
void mp_recipe_free(MpRecipe *recipe);
int mp_build(MpStore *store, const MpRecipe *recipe, const MpBuildOptions *options, MpError *error);
#ifdef __cplusplus
}
#endif
#endif
