#include "libjsonnet.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdbool.h>
#include <limits.h>

static char *read_all(FILE *f)
{
    size_t n = 0, cap = 4096;
    char *data = jsonnet_realloc(NULL, NULL, cap);
    while (!feof(f)) {
        if (n + 1 == cap) {
            cap *= 2;
            data = jsonnet_realloc(NULL, data, cap);
        }
        n += fread(data + n, 1, cap - n - 1, f);
        if (ferror(f)) {
            free(data);
            return NULL;
        }
    }
    data[n] = 0;
    return data;
}
/* Usage text from the pinned upstream CLI, Apache-2.0. */
static void usage(FILE *out)
{
    fprintf(out, "Jsonnet commandline interpreter %s\n", jsonnet_version());
    fputs("\n"
          "jsonnet {<option>} <filename>\n"
          "\n"
          "Available options:\n"
          "  -h / --help             This message\n"
          "  -e / --exec             Treat filename as code\n"
          "  -J / --jpath <dir>      Specify an additional library search dir (right-most wins)\n"
          "  -o / --output-file <file> Write to the output file rather than stdout\n"
          "  -m / --multi <dir>      Write multiple files to the directory, list files on stdout\n"
          "  -y / --yaml-stream      Write output as a YAML stream of JSON documents\n"
          "  -S / --string           Expect a string, manifest as plain text\n"
          "  --no-trailing-newline   Do not add a trailing newline to the output\n"
          "  -s / --max-stack <n>    Number of allowed stack frames\n"
          "  -t / --max-trace <n>    Max length of stack trace before cropping\n"
          "  --gc-min-objects <n>    Do not run garbage collector until this many\n"
          "  --gc-growth-trigger <n> Run garbage collector after this amount of object growth\n"
          "  --version               Print version\n"
          "Available options for specifying values of 'external' variables:\n"
          "Provide the value as a string:\n"
          "  -V / --ext-str <var>[=<val>]     If <val> is omitted, get from environment var <var>\n"
          "       --ext-str-file <var>=<file> Read the string from the file\n"
          "Provide a value as Jsonnet code:\n"
          "  --ext-code <var>[=<code>]    If <code> is omitted, get from environment var <var>\n"
          "  --ext-code-file <var>=<file> Read the code from the file\n"
          "Available options for specifying values of 'top-level arguments':\n"
          "Provide the value as a string:\n"
          "  -A / --tla-str <var>[=<val>]     If <val> is omitted, get from environment var <var>\n"
          "       --tla-str-file <var>=<file> Read the string from the file\n"
          "Provide a value as Jsonnet code:\n"
          "  --tla-code <var>[=<code>]    If <code> is omitted, get from environment var <var>\n"
          "  --tla-code-file <var>=<file> Read the code from the file\n"
          "Environment variables:\n"
          "JSONNET_PATH is a colon (semicolon on Windows) separated list of directories added\n"
          "in reverse order before the paths specified by --jpath (i.e. left-most wins)\n"
          "E.g. JSONNET_PATH=a:b jsonnet -J c -J d is equivalent to:\n"
          "JSONNET_PATH=d:c:a:b jsonnet\n"
          "jsonnet -J b -J a -J c -J d\n"
          "\n"
          "In all cases:\n"
          "<filename> can be - (stdin)\n"
          "Multichar options are expanded e.g. -abc becomes -a -b -c.\n"
          "The -- option suppresses option processing for subsequent arguments.\n"
          "Note that since filenames and jsonnet programs can begin with -, it is advised to\n"
          "use -- if the argument is unknown, e.g. jsonnet -- \"$FILENAME\"."
          "\n",
          out);
}
static int error(const char *msg)
{
    fprintf(stderr, "%s\n", msg);
    return 1;
}
static int run(struct JsonnetVm *vm, int argc, char **argv)
{
    const char *input = NULL, *outpath = NULL, *dir = NULL;
    int execute = 0, flags = 1, stream = 0, newline = 1;
    const char *paths = getenv("JSONNET_PATH");
    if (paths) {
        char *p = jsonnet_realloc(vm, NULL, strlen(paths) + 1);
        strcpy(p, paths);
        char *end;
        while ((end = strrchr(p, ':'))) {
            if (end[1])
                jsonnet_jpath_add(vm, end + 1);
            *end = 0;
        }
        if (*p)
            jsonnet_jpath_add(vm, p);
        free(p);
    }
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
#define IS(s) (!strcmp(arg, (s)))
        if (flags && IS("--")) {
            flags = 0;
            continue;
        }
        if (!flags || arg[0] != '-' || IS("-")) {
            if (input)
                return error("ERROR: only one filename is allowed\n");
            input = arg;
            continue;
        }
        if (IS("--help") || IS("-h")) {
            usage(stdout);
            return 0;
        }
        if (IS("--version") || IS("-v")) {
            printf("Jsonnet commandline interpreter %s\n", jsonnet_version());
            return 0;
        }
        if (IS("-e") || IS("--exec")) {
            execute = 1;
            continue;
        }
        if (IS("-S") || IS("--string")) {
            jsonnet_string_output(vm, 1);
            continue;
        }
        if (IS("-y") || IS("--yaml-stream")) {
            stream = 1;
            continue;
        }
        if (IS("--no-trailing-newline")) {
            jsonnet_set_trailing_newline(vm, 0);
            newline = 0;
            continue;
        }
        if (++i == argc)
            return error("missing option argument");
        const char *val = argv[i];
        if (IS("-J") || IS("--jpath")) {
            if (!*val)
                return error("ERROR: -J argument was empty string");
            jsonnet_jpath_add(vm, val);
        } else if (IS("-m") || IS("--multi"))
            dir = val;
        else if (IS("-o") || IS("--output-file")) {
            if (!*val)
                return error("ERROR: -o argument was empty string");
            outpath = val;
        } else if (IS("-s") || IS("--max-stack") || IS("-t") || IS("--max-trace") ||
                   IS("--gc-min-objects")) {
            char *end;
            errno = 0;
            unsigned long n = strtoul(val, &end, 10);
            bool stack = IS("-s") || IS("--max-stack");
            if (errno || !*val || *val == '-' || *end || n > UINT_MAX || (stack && !n)) {
                fprintf(stderr, "ERROR: invalid %s value: %s\n",
                        stack                    ? "--max-stack"
                        : IS("--gc-min-objects") ? arg
                                                 : "--max-trace",
                        val);
                return 1;
            }
            if (IS("-s") || IS("--max-stack"))
                jsonnet_max_stack(vm, (unsigned)n);
            else if (IS("--gc-min-objects"))
                jsonnet_gc_min_objects(vm, (unsigned)n);
            else
                jsonnet_max_trace(vm, (unsigned)n);
        } else if (IS("--gc-growth-trigger"))
            jsonnet_gc_growth_trigger(vm, strtod(val, NULL));
        else if (IS("-V") || IS("-A") || IS("--ext-str") || IS("--ext-code") ||
                 IS("--ext-str-file") || IS("--ext-code-file") || IS("--tla-str") ||
                 IS("--tla-code") || IS("--tla-str-file") || IS("--tla-code-file")) {
            int tla = IS("-A") || !strncmp(arg, "--tla-", 6), code = strstr(arg, "code") != NULL;
            char *key = jsonnet_realloc(vm, NULL, strlen(val) + 1);
            strcpy(key, val);
            char *eq = strchr(key, '=');
            const char *v;
            char *file_content = NULL;
            if (eq) {
                *eq = 0;
                v = eq + 1;
            } else
                v = getenv(key);
            if (!v) {
                free(key);
                return error("missing variable value");
            }
            if (strstr(arg, "-file")) {
                /* Evaluate code files with their own directory as the import base. */
                FILE *fp = fopen(v, "rb");
                if (!fp) {
                    free(key);
                    return error("could not read variable file");
                }
                file_content = read_all(fp);
                fclose(fp);
                if (!file_content) {
                    free(key);
                    return error("read failed");
                }
                if (code) {
                    size_t n = strlen(v);
                    char *imp = jsonnet_realloc(vm, NULL, 2 * n + 12);
                    char *dst = imp;
                    memcpy(dst, "import \"", 8);
                    dst += 8;
                    for (size_t j = 0; j < n; j++) {
                        if (v[j] == '"' || v[j] == '\\')
                            *dst++ = '\\';
                        *dst++ = v[j];
                    }
                    strcpy(dst, "\"");
                    free(file_content);
                    file_content = imp;
                }
                v = file_content;
            }
            if (tla)
                (code ? jsonnet_tla_code : jsonnet_tla_var)(vm, key, v);
            else
                (code ? jsonnet_ext_code : jsonnet_ext_var)(vm, key, v);
            free(file_content);
            free(key);
        } else
            return error("unknown option");
#undef IS
    }
    if (!input) {
        fputs("ERROR: must give filename\n\n", stderr);
        usage(stderr);
        return 1;
    }
    if (stream && !newline) {
        fputs("ERROR: cannot use --no-trailing-newline with --yaml-stream\n", stderr);
        usage(stderr);
        return 1;
    }
    if (stream && dir)
        return error("incompatible stream options");
    char *buffer = NULL;
    const char *snippet = execute ? input : NULL;
    const char *file = execute ? "<cmdline>" : input;
    if (!execute && !strcmp(input, "-")) {
        buffer = read_all(stdin);
        if (!buffer)
            return error("could not read stdin");
        snippet = buffer;
        file = "<stdin>";
    }
    if (!snippet) {
        FILE *fp = fopen(file, "rb");
        if (!fp) {
            fprintf(stderr, "Opening input file: %s: %s\n", file, strerror(errno));
            return 1;
        }
        buffer = read_all(fp);
        fclose(fp);
        if (!buffer)
            return error("failed to read input file");
        snippet = buffer;
    }
    int err = 0;
    char *result;
    if (dir)
        result = snippet ? jsonnet_evaluate_snippet_multi(vm, file, snippet, &err)
                         : jsonnet_evaluate_file_multi(vm, file, &err);
    else if (stream)
        result = snippet ? jsonnet_evaluate_snippet_stream(vm, file, snippet, &err)
                         : jsonnet_evaluate_file_stream(vm, file, &err);
    else
        result = snippet ? jsonnet_evaluate_snippet(vm, file, snippet, &err)
                         : jsonnet_evaluate_file(vm, file, &err);
    free(buffer);
    if (err) {
        fputs(result, stderr);
        free(result);
        return 1;
    }
    FILE *out = outpath ? fopen(outpath, "wb") : stdout;
    if (!out) {
        free(result);
        return error("could not open output");
    }
    if (dir) {
        for (char *p = result; *p;) {
            size_t size = strlen(dir) + strlen(p) + 2;
            char *path = jsonnet_realloc(vm, NULL, size);
            snprintf(path, size, "%s/%s", dir, p);
            p += strlen(p) + 1;
            FILE *fp = fopen(path, "wb");
            if (!fp) {
                free(path);
                err = error("could not open output file");
                break;
            }
            if (fputs(p, fp) < 0)
                err = 1;
            if (fclose(fp))
                err = 1;
            fprintf(out, "%s\n", path);
            free(path);
            p += strlen(p) + 1;
        }
    } else if (stream) {
        char *p = result;
        for (; *p; p += strlen(p) + 1)
            fprintf(out, "---\n%s", p);
        if (p != result)
            fputs("...\n", out);
    } else
        fputs(result, out);
    if (ferror(out))
        err = 1;
    if (outpath && fclose(out))
        err = 1;
    free(result);
    return err;
}
int main(int argc, char **argv)
{
    /* Expand short option groups before -- as in the reference CLI. */
    size_t slots = 1;
    for (int i = 1; i < argc; i++)
        slots += strlen(argv[i]) + 1;
    if (slots > INT_MAX)
        return error("too many command-line arguments");
    char **args = calloc(slots + 1, sizeof *args);
    char *shorts = calloc(slots, 3);
    if (!args || !shorts)
        abort();
    int n = 0;
    bool options = true;
    args[n++] = argv[0];
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--"))
            options = false;
        if (options && arg[0] == '-' && arg[1] && arg[1] != '-' && arg[2]) {
            for (size_t j = 1; arg[j]; j++) {
                char *word = shorts + 3 * (size_t)n;
                word[0] = '-';
                word[1] = arg[j];
                args[n++] = word;
            }
        } else
            args[n++] = argv[i];
    }
    struct JsonnetVm *vm = jsonnet_make();
    int status = run(vm, n, args);
    jsonnet_destroy(vm);
    free(shorts);
    free(args);
    return status;
}
