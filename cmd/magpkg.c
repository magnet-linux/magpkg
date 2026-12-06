#include "magpkg.h"
#include "evaluate.h"
#include <getopt.h>
#include <inttypes.h>
#include <stdbool.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t stopping;
static void stop(int sig)
{
    (void)sig;
    stopping = 1;
}
static void report(void *ctx, const char *status, const char *name, const char *hash,
                   const char *path)
{
    (void)ctx;
    printf("%s\t%s-%s\t%s\n", status, name, hash, path);
    fflush(stdout);
}

typedef struct {
    size_t built, cached;
    unsigned jobs;
    bool verbose, reported_error;
} BuildLog;

static void log_progress(void *data, const MpBuildProgress *event)
{
    static const char *const phases[] = {
        [MP_BUILD_STORE] = "checking store",
        [MP_BUILD_FETCH] = "fetching",
        [MP_BUILD_SOURCE_CACHED] = "cached source",
        [MP_BUILD_WAIT_SOURCE] = "waiting for source lock",
        [MP_BUILD_WAIT_PACKAGE] = "waiting for package lock",
        [MP_BUILD_PREPARE] = "preparing build root",
        [MP_BUILD_RUN] = "running recipe",
        [MP_BUILD_PACK] = "packing archive",
        [MP_BUILD_CLEANUP] = "cleaning build directory",
        [MP_BUILD_PUBLISH] = "publishing archive",
        [MP_BUILD_BUILT] = "built",
        [MP_BUILD_CACHED] = "cached",
    };
    BuildLog *log = data;
    char duration[40], hash[16] = "", jobs[32] = "";
    uint64_t seconds = event->elapsed_ms / 1000;
    if (seconds >= 60)
        snprintf(duration, sizeof duration, "%" PRIu64 "m %02" PRIu64 "s", seconds / 60, seconds % 60);
    else
        snprintf(duration, sizeof duration, "%" PRIu64 ".%" PRIu64 "s", seconds,
                 (event->elapsed_ms % 1000) / 100);
    if (event->phase == MP_BUILD_COMPLETE) {
        fprintf(stderr, "magpkg: build complete: %zu built, %zu cached, %s elapsed\n",
                log->built, log->cached, duration);
        return;
    }
    if (log->verbose)
        snprintf(hash, sizeof hash, " [%.12s]", event->hash);
    const char *phase = phases[event->phase];
    const char *space = event->detail ? " " : "";
    const char *detail = event->detail ? event->detail : "";
    if (event->error) {
        fprintf(stderr, "magpkg: %s%s: failed while %s%s%s after %s: %s\n",
                event->name, hash, phase, space, detail, duration, event->error);
        log->reported_error = true;
        return;
    }
    if (event->phase == MP_BUILD_BUILT) {
        log->built++;
        fprintf(stderr, "magpkg: %s%s: built in %s\n", event->name, hash, duration);
        return;
    }
    if (event->phase == MP_BUILD_CACHED)
        log->cached++;
    if (event->phase == MP_BUILD_STORE ||
        (!log->verbose && (event->phase == MP_BUILD_CACHED || event->phase == MP_BUILD_SOURCE_CACHED ||
                           event->phase == MP_BUILD_PUBLISH)))
        return;
    if (event->phase == MP_BUILD_RUN && !event->detail)
        snprintf(jobs, sizeof jobs, " (%u jobs)", log->jobs);
    fprintf(stderr, "magpkg: %s%s: %s%s%s%s\n", event->name, hash, phase, space, detail, jobs);
}
static void report_clean(void *data, const char *path)
{
    (void)data;
    puts(path);
}
static void report_change(void *data, const char *action, const char *path)
{
    (void)data;
    printf("%s\t%s\n", action, path);
}
#define STORE_OPTION "  -s, --store PATH       Package store (default: $MAGPKG_STORE or ~/.magpkg/store).\n"
#define JSONNET_OPTIONS \
    "  -f, --file FILE        Read Jsonnet from a file or an HTTP(S) URL.\n" \
    "  -e, --expression EXPR  Evaluate inline Jsonnet.\n"
#define JOBS_OPTION "  -j, --parallelism N    Set BUILD_PARALLELISM for recipes (default: online CPU count).\n"
#define VERBOSE_OPTION "  -v, --verbose          Show cache hits, short recipe hashes, and archive publication.\n"
#define HELP_OPTION "  -h, --help             Show this help.\n"

struct CommandHelp {
    const char *name;
    const char *summary;
    const char *arguments;
    const char *details;
};

static const struct CommandHelp commands[] = {
    {"init", "Initialize a package store and print its absolute path.", "[--store PATH]",
     "\nOptions:\n" STORE_OPTION HELP_OPTION
     "\nExamples:\n"
     "  magpkg init\n"
     "  magpkg init --store ./store\n"},
    {"build", "Build packages and their dependencies into the store.",
     "(-f FILE | -e EXPR) [--store PATH] [--parallelism N] [-v]",
     "The Jsonnet recipe can return one package or an array of packages.\n"
     "\nOptions:\n" JSONNET_OPTIONS STORE_OPTION JOBS_OPTION VERBOSE_OPTION HELP_OPTION
     "\nExamples:\n"
     "  magpkg build -f packages/system.jsonnet\n"
     "  magpkg build -j 4 -e \"(import 'packages/packages.libsonnet').busybox\"\n"},
    {"export", "Write packages and their runtime dependencies as a tar archive.",
     "(-f FILE | -e EXPR) -o PATH [--format FORMAT] [--store PATH] [-j N] [-v]",
     "Select one package or an array. Named outputs must be new files.\n"
     "\nOptions:\n" JSONNET_OPTIONS STORE_OPTION JOBS_OPTION VERBOSE_OPTION
     "  -o, --output PATH      Archive filename, or - for stdout (default stream format: tar).\n"
     "      --format FORMAT    tar, tar.gz, or tar.zst. Inferred from filename (.tgz also accepted).\n"
     HELP_OPTION
     "\nExamples:\n"
     "  magpkg export -f selfhost/selfhost.jsonnet -o magpkg.tar.zst\n"
     "  magpkg export -f packages/system.jsonnet -o - | tar -tf -\n"},
    {"install", "Apply a complete package manifest to a target directory.",
     "--root DIR (-f FILE | -e EXPR) [--store PATH] [--parallelism N] [--dry-run] [-v]",
     "The Jsonnet array lists the desired packages. Omitting a package removes its\n"
     "managed files when no other selected package needs them.\n"
     "\nOptions:\n"
     "      --root DIR         Directory to manage.\n" JSONNET_OPTIONS STORE_OPTION JOBS_OPTION VERBOSE_OPTION
     "      --dry-run          Preview changes. Missing packages may be built in the store.\n"
     HELP_OPTION
     "\nExamples:\n"
     "  magpkg install --root ./image -f packages/system.jsonnet --dry-run\n"
     "  magpkg install --root ./image -f packages/system.jsonnet\n"},
    {"clean", "Remove abandoned downloads, staging files, and build directories.",
     "[--store PATH] [--dry-run]",
     "Cleanup preserves active work, published packages, and cached sources.\n"
     "\nOptions:\n" STORE_OPTION
     "      --dry-run          List the paths eligible for removal.\n" HELP_OPTION
     "\nExamples:\n"
     "  magpkg clean --dry-run\n"
     "  magpkg clean --store ./store\n"},
    {"venv", "Create or update a development environment from a package manifest.",
     "DIR (-f FILE | -e EXPR) [--store PATH] [--parallelism N] [--dry-run] [-v]",
     "The Jsonnet array lists the desired packages. Enter the environment with DIR/run.\n"
     "Run DIR/run --help for launcher options. Close active sessions before updating.\n"
     "\nOptions:\n" JSONNET_OPTIONS STORE_OPTION JOBS_OPTION VERBOSE_OPTION
     "      --dry-run          Preview changes. Missing packages may be built in the store.\n"
     HELP_OPTION
     "\nExamples:\n"
     "  magpkg venv .venv -f dev.jsonnet\n"
     "  magpkg venv .venv -e \"[(import 'packages/packages.libsonnet').buildEnv]\"\n"},
};

static const char run_help[] =
    "Start a shell or run a command in an existing development environment.\n\n"
    "Usage: DIR/run [OPTIONS] [--] [COMMAND [ARG ...]]\n\n"
    "With no command, start an interactive /bin/sh. Sessions share the host's /home\n"
    "and /tmp. The current working directory must be visible inside the environment.\n"
    "\nOptions (before COMMAND):\n"
    "      --ro PATH          Mount an absolute host path read-only. Repeatable.\n"
    "      --rw PATH          Mount an absolute host path read-write. Repeatable.\n"
    "      --                 End launcher options.\n" HELP_OPTION
    "\nExamples:\n"
    "  ./.venv/run\n"
    "  ./.venv/run --rw \"$PWD\" -- make test\n";

static void usage(FILE *out, const struct CommandHelp *cmd)
{
    if (cmd) {
        fprintf(out, "%s\n\nUsage: magpkg %s %s\n%s", cmd->summary, cmd->name, cmd->arguments,
                cmd->details);
        return;
    }
    fputs("Usage: magpkg COMMAND [OPTIONS]\n\nCommands:\n", out);
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
        fprintf(out, "  %-9s %s\n", commands[i].name, commands[i].summary);
    fputs("\nRun 'magpkg COMMAND --help' for options and examples.\n", out);
}

static bool ends_with(const char *text, const char *suffix)
{
    size_t n = strlen(text), m = strlen(suffix);
    return n >= m && !strcmp(text + n - m, suffix);
}

static int export_format(const char *path, const char *requested, MpExportFormat *result)
{
    static const struct {
        const char *name, *suffix;
        MpExportFormat format;
    } formats[] = {{"tar", ".tar", MP_EXPORT_TAR}, {"tar.gz", ".tar.gz", MP_EXPORT_GZIP},
                   {"tar.zst", ".tar.zst", MP_EXPORT_ZSTD}};
    int inferred = ends_with(path, ".tgz") ? MP_EXPORT_GZIP : -1;
    int selected = -1;
    for (size_t k = 0; k < sizeof formats / sizeof formats[0]; k++) {
        if (ends_with(path, formats[k].suffix))
            inferred = formats[k].format;
        if (requested && !strcmp(requested, formats[k].name))
            selected = formats[k].format;
    }
    if (requested && selected < 0)
        fprintf(stderr, "unknown export format '%s' (use tar, tar.gz, or tar.zst)\n", requested);
    else if (selected >= 0 && inferred >= 0 && selected != inferred)
        fprintf(stderr, "export format %s conflicts with filename %s\n", requested, path);
    else if (selected < 0 && inferred < 0 && strcmp(path, "-"))
        fprintf(stderr, "cannot infer export format from %s: specify --format\n", path);
    else {
        *result = selected >= 0 ? selected : inferred >= 0 ? inferred : MP_EXPORT_TAR;
        return 0;
    }
    return -1;
}

static bool help_option(const char *arg)
{
    return !strcmp(arg, "--help") || !strcmp(arg, "-h");
}

static int venv_run(int argc, char **argv)
{
    if (argc < 3) {
        fputs(run_help, stderr);
        return 2;
    }
    if (help_option(argv[2])) {
        fputs(run_help, stdout);
        return 0;
    }
    MpVenvMount *mounts = calloc(argc, sizeof *mounts);
    if (!mounts)
        return 125;
    size_t count = 0;
    int i = 3;
    while (i < argc && argv[i][0] == '-') {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        if (help_option(argv[i])) {
            fputs(run_help, stdout);
            free(mounts);
            return 0;
        }
        bool rw = !strcmp(argv[i], "--rw");
        if ((!rw && strcmp(argv[i], "--ro")) || i + 1 >= argc) {
            fprintf(stderr, "invalid run option: %s\n", argv[i]);
            fputs(run_help, stderr);
            free(mounts);
            return 2;
        }
        mounts[count++] = (MpVenvMount){.path = argv[i + 1], .writable = rw};
        i += 2;
    }
    MpError err = {0};
    int rc = mp_venv_run(argv[2], mounts, count, argv + i, &err);
    free(mounts);
    if (rc < 0) {
        fprintf(stderr, "magpkg: %s\n", err.message);
        return 125;
    }
    return rc;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(stderr, NULL);
        return 2;
    }
    if (help_option(argv[1])) {
        usage(stdout, NULL);
        return 0;
    }
    if (!strcmp(argv[1], "venv-run"))
        return venv_run(argc, argv);

    const struct CommandHelp *cmd = NULL;
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++) {
        if (!strcmp(argv[1], commands[i].name)) {
            cmd = &commands[i];
            break;
        }
    }
    if (!cmd) {
        fprintf(stderr, "unknown command: %s\n", argv[1]);
        usage(stderr, NULL);
        return 2;
    }
    bool venv = !strcmp(cmd->name, "venv");
    bool init = !strcmp(cmd->name, "init");
    bool clean = !strcmp(cmd->name, "clean"), dry_run = false;
    bool install = !strcmp(cmd->name, "install");
    bool exporting = !strcmp(cmd->name, "export");
    const char *requested_format = NULL;
    MpExportFormat format = MP_EXPORT_TAR;
    BuildLog log = {0};
    const char *target = NULL;
    const char *root = getenv("MAGPKG_STORE"), *file = NULL, *expr = NULL;
    char *default_root = NULL;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned jobs = cpus > 0 ? (unsigned)cpus : 1;
    struct option opts[] = {{"store", 1, 0, 's'},      {"file", 1, 0, 'f'},
                            {"expression", 1, 0, 'e'}, {"parallelism", 1, 0, 'j'},
                            {"help", 0, 0, 'h'},       {"dry-run", 0, 0, 'n'},
                            {"root", 1, 0, 'r'},       {"verbose", 0, 0, 'v'},
                            {"output", 1, 0, 'o'},     {"format", 1, 0, 256}, {0}};
    optind = 2;
    if (venv && argc > 2 && argv[2][0] != '-') {
        target = argv[2];
        optind++;
    }
    int c;
    while ((c = getopt_long(argc, argv, "e:f:s:j:o:hv", opts, NULL)) != -1) {
        if (c == 'h') {
            usage(stdout, cmd);
            return 0;
        }
        if (c == 's') {
            root = optarg;
            continue;
        }
        if (exporting && c == 256) {
            requested_format = optarg;
            continue;
        }
        if ((install && c == 'r') || (exporting && c == 'o')) {
            target = optarg;
            continue;
        }
        if ((venv || install || clean) && c == 'n') {
            dry_run = true;
            continue;
        }
        if (init || clean) {
            usage(stderr, cmd);
            return 2;
        }
        if (c == 'v')
            log.verbose = true;
        else if (c == 'e')
            expr = optarg;
        else if (c == 'f')
            file = optarg;
        else if (c == 'j') {
            char *end;
            errno = 0;
            unsigned long v = strtoul(optarg, &end, 10);
            if (errno || !v || *end || *optarg == '-' || v > UINT_MAX) {
                fputs("invalid parallelism\n", stderr);
                usage(stderr, cmd);
                return 2;
            }
            jobs = (unsigned)v;
        } else {
            usage(stderr, cmd);
            return 2;
        }
    }
    if (venv && !target && optind < argc)
        target = argv[optind++];
    if (((venv || install || exporting) && (!target || !*target)) || optind != argc ||
        (!init && !clean && ((file != NULL) == (expr != NULL)))) {
        usage(stderr, cmd);
        return 2;
    }
    if (exporting && export_format(target, requested_format, &format) < 0)
        return 2;
    if (!root || !*root) {
        const char *home = getenv("HOME");
        if (!home || !*home || asprintf(&default_root, "%s/.magpkg/store", home) < 0) {
            fputs("magpkg: cannot determine store root\n", stderr);
            return 1;
        }
        root = default_root;
    }
    MpError err = {{0}};
    MpStore *s = NULL;
    MpRecipe *recipe = NULL;
    int rc = 1;
    if (init && mp_store_init(root, &err) < 0)
        goto done;
    if (mp_store_open(root, &s, &err) < 0)
        goto done;
    if (init) {
        puts(mp_store_root(s));
        rc = 0;
        goto done;
    }
    struct sigaction action = {.sa_handler = stop};
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    if (clean) {
        MpCleanOptions options = {.dry_run = dry_run, .cancel = &stopping, .entry = report_clean};
        rc = mp_store_clean(s, &options, &err) < 0 ? 1 : 0;
        goto done;
    }
    char *error = NULL;
    JsonnetGraph *g = evaluate_manifest(file, expr, &stopping, &error);
    if (!g) {
        fprintf(stderr, "%s", error);
        free(error);
        goto done;
    }
    int parsed = mp_recipe_from_graph(g, &recipe, &err);
    jsonnet_graph_destroy(g);
    if (parsed < 0)
        goto done;
    log.jobs = jobs;
    MpBuildOptions options = {.parallelism = jobs, .artifact = report, .cancel = &stopping,
                              .data = &log, .progress = log_progress};
    if (exporting) {
        options.artifact = NULL;
        rc = mp_export(s, recipe, target, format, &options, &err) < 0;
    } else if (install || venv) {
        options.artifact = NULL;
        MpInstallOptions io = {.build = options, .dry_run = dry_run, .change = report_change};
        int result = venv ? mp_venv(s, recipe, target, &io, &err)
                          : mp_install(s, recipe, target, &io, &err);
        rc = result < 0;
    } else
        rc = mp_build(s, recipe, &options, &err) < 0 ? 1 : 0;
done:
    if (rc && *err.message && !log.reported_error)
        fprintf(stderr, "magpkg: %s\n", err.message);
    mp_recipe_free(recipe);
    mp_store_close(s);
    free(default_root);
    return rc;
}
