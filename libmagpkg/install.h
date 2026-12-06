#ifndef MP_INSTALL_INTERNAL_H
#define MP_INSTALL_INTERNAL_H
#include "internal.h"
#include <sqlite3.h>

enum EntryKind { ABSENT, DIRECTORY, REGULAR, LINK, OTHER };
typedef struct {
    int kind, mode;
    char sig[65]; /* SHA-256 of regular bytes or the literal symlink target */
} Fingerprint;
typedef struct {
    sqlite3 *db;
    int root, meta;
    const MpInstallOptions *options;
    MpError *err;
} Install;
int mpi_exec(Install *i, const char *format, ...);
sqlite3_stmt *mpi_query(Install *i, const char *format, ...);
int mpi_error(Install *i);
int mpi_stop(Install *i);
int mpi_prepare_closure(Install *i, MpStore *store, const MpRecipe *recipe);
int mpi_collect(Install *i, MpStore *store, const MpRecipe *recipe);
int mpi_plan(Install *i);
int mpi_apply(Install *i, bool recovering);
int mpi_parent(Install *i, const char *path, char name[NAME_MAX + 1]);
bool mpi_path_ok(const char *path);
bool mpi_equal(const Fingerprint *a, const Fingerprint *b);
Fingerprint mpi_columns(sqlite3_stmt *s, int col);
int mpi_inspect(Install *i, int parent, const char *name, Fingerprint *fp);
#endif
