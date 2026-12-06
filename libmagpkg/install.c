#include "install.h"
#include <stdarg.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <linux/fs.h>

/* The on-disk manifest and intent journal share a version. All other names
   beneath an install root's private .magpkg directory are implementation data. */
#define APP_ID 1297107785
#define MANIFEST_SCHEMA(prefix)                                                                    \
    "CREATE TABLE " prefix "files(path TEXT PRIMARY KEY,kind INTEGER,mode INTEGER,sig TEXT,owned " \
    "INTEGER,first_owner TEXT);"                                                                   \
    "CREATE TABLE " prefix "owners(path TEXT,pkg TEXT,PRIMARY KEY(path,pkg));"                     \
    "CREATE TABLE " prefix "packages(hash TEXT PRIMARY KEY,name TEXT,root INTEGER);"

int mpi_error(Install *i)
{
    return mp_fail(i->err, "install database: %s", sqlite3_errmsg(i->db));
}
int mpi_stop(Install *i)
{
    return i->options->build.cancel && *i->options->build.cancel
               ? mp_fail(i->err, "operation cancelled")
               : 0;
}
int mpi_exec(Install *i, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    char *sql = sqlite3_vmprintf(fmt, args);
    va_end(args);
    if (!sql)
        return mp_fail(i->err, "allocate SQL statement");
    int rc = sqlite3_exec(i->db, sql, NULL, NULL, NULL);
    sqlite3_free(sql);
    return rc == SQLITE_OK ? 0 : mpi_error(i);
}
sqlite3_stmt *mpi_query(Install *i, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    char *sql = sqlite3_vmprintf(fmt, args);
    va_end(args);
    if (!sql) {
        mp_fail(i->err, "allocate SQL statement");
        return NULL;
    }
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(i->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        mpi_error(i);
    sqlite3_free(sql);
    return stmt;
}
static int sql_open(Install *i, const char *path, int flags, sqlite3 **out)
{
    int rc = sqlite3_open_v2(path, out, flags | SQLITE_OPEN_NOFOLLOW, NULL);
    if (rc != SQLITE_OK) {
        mp_fail(i->err, "open install database %s: %s", path, sqlite3_errmsg(*out));
        sqlite3_close(*out);
        *out = NULL;
        return -1;
    }
    sqlite3_db_config(*out, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, NULL);
    return 0;
}
static int meta_path(Install *i, const char *name, char path[PATH_MAX])
{
    char fd[80], base[PATH_MAX];
    snprintf(fd, sizeof fd, "/proc/self/fd/%d", i->meta);
    if (!realpath(fd, base))
        return mp_syserr(i->err, "locate install metadata");
    return mp_pathf(path, i->err, "%s/%s", base, name);
}
static int exists(Install *i, const char *name)
{
    struct stat st;
    if (fstatat(i->meta, name, &st, AT_SYMLINK_NOFOLLOW) < 0)
        return errno == ENOENT ? 0 : mp_syserr(i->err, name);
    return S_ISREG(st.st_mode) ? 1 : mp_fail(i->err, "invalid install metadata: %s", name);
}
static int verified(Install *i, sqlite3 *db)
{
    sqlite3_stmt *s = NULL;
    int rc = sqlite3_prepare_v2(
        db, "SELECT application_id,user_version FROM pragma_application_id(),pragma_user_version()",
        -1, &s, NULL);
    bool valid = rc == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW &&
                 sqlite3_column_int(s, 0) == APP_ID && sqlite3_column_int(s, 1) == 1;
    sqlite3_finalize(s);
    return valid ? 0 : mp_fail(i->err, "unrecognized install state in .magpkg");
}
/* An interrupted write can leave a hot rollback journal beside a scratch
   database. Discard the pair before reusing its private scratch name. */
static int reset_scratch(Install *i, const char *name, char path[PATH_MAX])
{
    char sidecar[NAME_MAX + 1];
    snprintf(sidecar, sizeof sidecar, "%s-journal", name);
    if (unlinkat(i->meta, sidecar, 0) < 0 && errno != ENOENT)
        return mp_syserr(i->err, sidecar);
    if (unlinkat(i->meta, name, 0) < 0 && errno != ENOENT)
        return mp_syserr(i->err, name);
    return meta_path(i, name, path);
}
static int write_journal(Install *i)
{
    char path[PATH_MAX];
    sqlite3 *dest = NULL;
    if (reset_scratch(i, "journal.new", path) < 0)
        return -1;
    if (sql_open(i, path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, &dest) < 0)
        return -1;
    sqlite3_backup *copy = sqlite3_backup_init(dest, "main", i->db, "main");
    bool ok = false;
    if (copy) {
        int rc = sqlite3_backup_step(copy, -1);
        ok = sqlite3_backup_finish(copy) == SQLITE_OK && rc == SQLITE_DONE;
    }
    if (!ok)
        mp_fail(i->err, "save install journal: %s", sqlite3_errmsg(dest));
    sqlite3_close(dest);
    if (!ok)
        return -1;
    if (renameat(i->meta, "journal.new", i->meta, "journal") < 0 || fsync(i->meta) < 0)
        return mp_syserr(i->err, path);
    return 0;
}
static int commit_manifest(Install *i)
{
    char path[PATH_MAX];
    if (reset_scratch(i, "state.new", path) < 0)
        return -1;
    int newfd =
        openat(i->meta, "state.new", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (newfd < 0)
        return mp_syserr(i->err, path);
    close(newfd);
    if (mpi_exec(i, "ATTACH %Q AS final", path) < 0)
        return -1;
    if (mpi_exec(i,
                 "PRAGMA final.synchronous=FULL;BEGIN;" MANIFEST_SCHEMA(
                     "final.") "INSERT INTO final.files SELECT * FROM files;INSERT INTO "
                               "final.owners SELECT * FROM owners;"
                               "INSERT INTO final.packages SELECT * FROM packages;"
                               "PRAGMA final.application_id=%d;PRAGMA "
                               "final.user_version=1;COMMIT;DETACH final",
                 APP_ID) < 0)
        return -1;
    if (renameat(i->meta, "state.new", i->meta, "state") < 0 || fsync(i->meta) < 0)
        return mp_syserr(i->err, "publish install manifest");
    return 0;
}
static int finish_journal(Install *i, bool recovering)
{
    sqlite3 *work = i->db, *journal = NULL;
    char path[PATH_MAX];
    if (meta_path(i, "journal", path) < 0 || sql_open(i, path, SQLITE_OPEN_READWRITE, &journal) < 0)
        return -1;
    i->db = journal;
    int rc = verified(i, journal);
    if (!rc)
        rc = mpi_apply(i, recovering);
    if (!rc)
        rc = commit_manifest(i);
    sqlite3_close(journal);
    i->db = work;
    if (!rc && (unlinkat(i->meta, "journal", 0) < 0 || fsync(i->meta) < 0))
        rc = mp_syserr(i->err, "finish install");
    return rc;
}
static int load_state(Install *i)
{
    if (i->root < 0)
        return 0;
    i->meta = openat(i->root, ".magpkg", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (i->meta < 0)
        return errno == ENOENT ? 0
                               : mp_fail(i->err, "conflict at .magpkg: invalid metadata directory");
    int journal = exists(i, "journal");
    if (journal < 0)
        return -1;
    int state = exists(i, "state");
    if (state < 0)
        return -1;
    if (!journal && !state)
        return mp_fail(i->err, "conflict at .magpkg: unmanaged directory");
    if (journal) {
        if (i->options->dry_run)
            return mp_fail(i->err, "interrupted install: rerun without --dry-run to resume");
        if (finish_journal(i, true) < 0)
            return -1;
    }
    char path[PATH_MAX];
    sqlite3 *db = NULL;
    if (meta_path(i, "state", path) < 0 || sql_open(i, path, SQLITE_OPEN_READONLY, &db) < 0)
        return -1;
    int rc = verified(i, db);
    sqlite3_close(db);
    if (!rc)
        rc =
            mpi_exec(i, "ATTACH %Q AS previous;INSERT INTO old SELECT * FROM previous.files", path);
    return rc;
}
static int validate_tree(Install *i)
{
    sqlite3_stmt *s = mpi_query(i, "SELECT path FROM files");
    if (!s)
        return -1;
    int rc = 0, step;
    while ((step = sqlite3_step(s)) == SQLITE_ROW) {
        const char *p = (const char *)sqlite3_column_text(s, 0), *slash = strrchr(p, '/');
        if (!slash)
            continue;
        char parent[PATH_MAX];
        size_t n = slash - p;
        memcpy(parent, p, n);
        parent[n] = 0;
        sqlite3_stmt *q = mpi_query(i, "SELECT kind FROM files WHERE path=%Q", parent);
        if (!q) {
            rc = -1;
            break;
        }
        bool ok = sqlite3_step(q) == SQLITE_ROW && sqlite3_column_int(q, 0) == DIRECTORY;
        sqlite3_finalize(q);
        if (!ok) {
            rc = mp_fail(i->err, "package conflict at %s: %s requires a directory", parent, p);
            break;
        }
    }
    if (!rc && step != SQLITE_DONE)
        rc = mpi_error(i);
    sqlite3_finalize(s);
    return rc;
}
static int report_plan(Install *i)
{
    if (!i->options->change)
        return 0;
    sqlite3_stmt *s = mpi_query(i, "SELECT act,path FROM ops ORDER BY phase,CASE WHEN phase "
                                   "IN(0,3) THEN -length(path) ELSE length(path) END,path");
    if (!s)
        return -1;
    int step;
    while ((step = sqlite3_step(s)) == SQLITE_ROW)
        i->options->change(i->options->data, (const char *)sqlite3_column_text(s, 0),
                           (const char *)sqlite3_column_text(s, 1));
    sqlite3_finalize(s);
    return step == SQLITE_DONE ? 0 : mpi_error(i);
}
static int changed(Install *i)
{
    const char *test =
        i->meta < 0 ? "SELECT EXISTS(SELECT 1 FROM packages)"
                    : "SELECT EXISTS(SELECT 1 FROM ops) OR "
                      "EXISTS(SELECT * FROM files EXCEPT SELECT * FROM previous.files) OR "
                      "EXISTS(SELECT * FROM previous.files EXCEPT SELECT * FROM files) OR "
                      "EXISTS(SELECT * FROM owners EXCEPT SELECT * FROM previous.owners) OR "
                      "EXISTS(SELECT * FROM previous.owners EXCEPT SELECT * FROM owners) OR "
                      "EXISTS(SELECT * FROM packages EXCEPT SELECT * FROM previous.packages) OR "
                      "EXISTS(SELECT * FROM previous.packages EXCEPT SELECT * FROM packages)";
    sqlite3_stmt *s = mpi_query(i, "%s", test);
    if (!s)
        return -1;
    int rc = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int(s, 0) : mpi_error(i);
    sqlite3_finalize(s);
    if (i->meta >= 0 && mpi_exec(i, "DETACH previous") < 0)
        return -1;
    return rc;
}
static int publish_intent(Install *i)
{
    if (i->meta >= 0)
        return write_journal(i);
    /* Publish the first journal and its private directory together. */
    unsigned char token[12];
    sqlite3_randomness(sizeof token, token);
    char tmp[64] = ".magpkg-txn-init-";
    for (size_t j = 0; j < sizeof token; j++)
        snprintf(tmp + 17 + j * 2, 3, "%02x", token[j]);
    if (mkdirat(i->root, tmp, 0700) < 0)
        return mp_syserr(i->err, tmp);
    i->meta = openat(i->root, tmp, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    int rc = i->meta < 0 ? mp_syserr(i->err, tmp) : write_journal(i);
    if (!rc && syscall(SYS_renameat2, i->root, tmp, i->root, ".magpkg", RENAME_NOREPLACE) < 0)
        rc = mp_syserr(i->err, "publish .magpkg");
    if (rc) {
        if (i->meta >= 0) {
            unlinkat(i->meta, "journal.new", 0);
            unlinkat(i->meta, "journal", 0);
        }
        unlinkat(i->root, tmp, AT_REMOVEDIR);
    } else if (fsync(i->root) < 0)
        rc = mp_syserr(i->err, "sync install root");
    return rc;
}

/* Collect the desired filesystem before touching the installation or export destination. */
int mpi_prepare_closure(Install *i, MpStore *store, const MpRecipe *recipe)
{
    if (mp_build(store, recipe, &i->options->build, i->err) < 0 ||
        sql_open(i, "", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, &i->db) < 0)
        return -1;
    if (mpi_exec(i, "PRAGMA application_id=%d; PRAGMA user_version=1;" MANIFEST_SCHEMA("")
                    "CREATE TABLE chunks(path TEXT,seq INTEGER,data BLOB,PRIMARY KEY(path,seq));",
                 APP_ID) < 0 || mpi_collect(i, store, recipe) < 0)
        return -1;
    return validate_tree(i);
}

int mp_install_root(MpStore *store, const MpRecipe *recipe, const char *root,
               const MpInstallOptions *options, bool try_lock, MpError *err)
{
    const MpInstallOptions defaults = {0};
    Install i = {.root = -1, .meta = -1, .options = options ? options : &defaults, .err = err};
    if (!root || !*root)
        return mp_fail(err, "install requires an explicit root directory");
    if (!recipe->root_array)
        return mp_fail(err, "install recipe must return an array of packages");
    int rc = mpi_prepare_closure(&i, store, recipe);
    if (rc < 0)
        goto done;
    rc = mpi_exec(
        &i,
        "CREATE TABLE old AS SELECT * FROM files WHERE 0;CREATE UNIQUE INDEX old_path ON old(path);"
        "CREATE TABLE txn AS SELECT lower(hex(randomblob(16))) AS token;"
        "CREATE TABLE ops(id INTEGER PRIMARY KEY,phase INTEGER,act TEXT,path TEXT,kind "
        "INTEGER,mode INTEGER,sig TEXT,akind INTEGER,amode INTEGER,asig TEXT,done INTEGER "
        "DEFAULT 0);"
        "CREATE INDEX op_path ON ops(path,phase);CREATE INDEX op_order ON ops(phase,CASE "
        "WHEN phase IN(0,3) THEN -length(path) ELSE length(path) END,path) WHERE done=0;");
    if (rc)
        goto done;
    i.root = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (i.root < 0 && errno == ENOENT && !i.options->dry_run) {
        if (mkdir(root, 0755) < 0 && errno != EEXIST) {
            rc = mp_syserr(err, root);
            goto done;
        }
        i.root = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    }
    if (i.root < 0 && !(errno == ENOENT && i.options->dry_run)) {
        rc = mp_syserr(err, root);
        goto done;
    }
    if (i.root >= 0) {
        while (flock(i.root, LOCK_EX | (try_lock ? LOCK_NB : 0)) < 0) {
            if (try_lock && errno == EWOULDBLOCK) {
                rc = mp_fail(err, "environment is in use: %s", root);
                goto done;
            }
            if (errno != EINTR) {
                rc = mp_syserr(err, "lock install root");
                goto done;
            }
            if (mpi_stop(&i) < 0) {
                rc = -1;
                goto done;
            }
        }
    }
    if ((rc = load_state(&i)) < 0 || (rc = mpi_exec(&i, "BEGIN")) < 0)
        goto done;
    rc = mpi_plan(&i);
    if (rc != 0) {
        if (rc > 0 && i.options->dry_run)
            report_plan(&i);
        rc = -1;
        goto done;
    }
    if ((rc = mpi_exec(&i, "COMMIT")) < 0 || (rc = report_plan(&i)) < 0)
        goto done;
    int needed = changed(&i);
    if (needed < 0) {
        rc = -1;
        goto done;
    }
    if (!needed || i.options->dry_run)
        goto done;
    if ((rc = mpi_stop(&i)) < 0 || (rc = mpi_exec(&i, "VACUUM")) < 0 ||
        (rc = publish_intent(&i)) < 0)
        goto done;
    rc = finish_journal(&i, false);
done:
    if (i.meta >= 0)
        close(i.meta);
    if (i.root >= 0)
        close(i.root);
    sqlite3_close(i.db);
    return rc;
}

int mp_install(MpStore *store, const MpRecipe *recipe, const char *root,
               const MpInstallOptions *options, MpError *err)
{
    return mp_install_root(store, recipe, root, options, false, err);
}
