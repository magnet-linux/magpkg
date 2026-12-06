#ifndef JN_INTERNAL_H
#define JN_INTERNAL_H

#include "libjsonnet.h"
#include "tinygc.h"
#include "libjsonnet_graph.h"
#include <stdbool.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

typedef JsonnetStringView Str;
typedef struct ArenaBlock ArenaBlock;
typedef struct {
    ArenaBlock *head;
    size_t allocated, limit;
    jmp_buf *escape;
    tinygc_t *gc;
    size_t next_gc, gc_min;
    double gc_growth;
} Arena;
void *jn_reserve(Arena *, size_t count, size_t width);
void jn_clear_arena(Arena *);
Str jn_copy_str(Arena *, const char *, size_t);
static inline Str str(const char *s)
{
    return (Str){s, strlen(s)};
}
int jn_str_cmp(Str, Str);
static inline bool same(Str a, Str b)
{
    return jn_str_cmp(a, b) == 0;
}
typedef struct {
    char *data;
    size_t len, cap;
} Buffer;
void jn_append(Arena *, Buffer *, const char *, size_t);
void jn_utf8_append(Arena *, Buffer *, unsigned);
int jn_utf8_read(Str, size_t *);
#define NEW(a, T) ((T *)jn_reserve((a), 1, sizeof(T)))

typedef struct {
    const char *file;
    size_t line, col, end_line, end_col;
} Loc;
typedef struct Expr Expr;
typedef struct Item Item;
typedef struct Clause Clause;
typedef enum {
    E_NULL,
    E_BOOL,
    E_NUM,
    E_STR,
    E_VAR,
    E_ARRAY,
    E_OBJECT,
    E_LOCAL,
    E_FUNC,
    E_CALL,
    E_INDEX,
    E_SLICE,
    E_UNARY,
    E_BINARY,
    E_IF,
    E_ASSERT,
    E_ERROR,
    E_IMPORT,
    E_STD,
    E_PAREN
} ExprKind;
struct Clause {
    Str name;
    Expr *value;
    Clause *next;
}; /* nameless clause = if */
typedef enum { ITEM_VALUE, ITEM_FIELD, ITEM_LOCAL, ITEM_ASSERT } ItemKind;
struct Item {
    ItemKind kind;
    Str name;
    Expr *key, *body;
    unsigned visibility;
    bool additive, computed;
    Loc loc;
    Item *next;
};
struct Expr {
    ExprKind kind;
    Loc loc;
    Str text;
    double num;
    Expr *a, *b, *c, *d;
    Item *items;
    Clause *clauses;
    bool strict;
};

typedef struct Context Context;
typedef struct Env Env;
typedef struct Value Value;
typedef struct Thunk Thunk;
typedef struct Entry Entry;
typedef struct Layer Layer;
typedef struct Binding Binding;
typedef struct Native Native;
typedef struct Opt Opt;
typedef struct Imported Imported;
typedef struct Cache Cache;
struct Binding {
    Str name;
    Thunk *thunk;
    Binding *next;
};
struct Env {
    Env *parent;
    Binding *vars;
    Value *self, *root;
    size_t super_limit;
};
typedef enum { V_NULL, V_BOOL, V_NUM, V_STR, V_ARRAY, V_OBJECT, V_FUNC } Type;
struct Thunk {
    Str name;
    Expr *body;
    Env *env;
    Value *value;
    Value *map_func;
    Thunk *arg;
};
struct Entry {
    Str key;
    Item *field;
    Env *env;
    Value *constant;
};
struct Layer {
    bool cache_fields;
    Value *leaf;
    Str omit;
    size_t skip_layers;
    Entry *fields;
    size_t n, cap;
    Item *items;
    Env *env;
};
struct Value {
    Type type;
    double num;
    Str text;
    size_t n, cap;
    Thunk **elements;
    Layer **layers;
    Cache *cache;
    bool checked;
    Expr *function;
    Env *env;
    const char *builtin;
    Native *native;
};
struct Opt {
    char *key, *val;
    bool code;
    Opt *next;
};
struct Native {
    char *name;
    char **params;
    size_t n;
    JsonnetNativeCallback *cb;
    void *ctx;
    Native *next;
};
struct JsonnetVm {
    unsigned max_stack, max_trace, gc_min;
    double gc_growth;
    bool string_output, newline;
    JsonnetImportCallback *importer;
    bool import_from_file;
    void *import_ctx;
    Opt *ext, *tla, *paths;
    Native *natives;
    size_t memory_limit; /* internal evaluation budget for fuzzing */
};
typedef struct Cleanup {
    void (*fn)(void *);
    void *arg;
    struct Cleanup *next;
} Cleanup;
Cleanup *jn_on_exit_eval(Context *, void (*)(void *), void *);
void jn_finish_cleanup(Cleanup *);
typedef struct Frame {
    Loc loc;
    const char *kind;
    Str name;
    struct Frame *prev;
} Frame;
void jn_push_frame(Context *, Frame *, const char *, Str);
void jn_pop_frame(Context *, Frame *);
struct Context {
    Frame *trace;
    unsigned calls;
    bool preserve_identity;
    Env *current_env;
    Cleanup *cleanup;
    Arena mem;
    struct JsonnetVm *vm;
    jmp_buf escape;
    char *error;
    unsigned depth;
    Loc loc;
    Value *stdlib;
    Imported *imports;
    Binding *ext;
};
_Noreturn void jn_fail(Context *, const char *, ...);
_Noreturn void jn_syntax(Context *, Loc, const char *, ...);
void jn_enter(Context *);
void jn_leave(Context *);
Expr *jn_parse(Context *, const char *, Str);
void jn_check_expr(Context *, Expr *);
Value *jn_eval(Context *, Expr *, Env *);
Value *jn_force(Context *, Thunk *);
Value *jn_value(Context *, Type);
Value *jn_number(Context *, double);
Value *jn_string_value(Context *, Str);
Value *jn_boolean(Context *, bool);
Value *jn_array(Context *, size_t);
void jn_push_element(Context *, Value *, Thunk *);
Thunk *jn_lazy(Context *, Expr *, Env *);
Thunk *jn_ready(Context *, Value *);
Env *jn_scope(Context *, Env *);
void jn_bind(Context *, Env *, Str, Thunk *);
Value *jn_invoke(Context *, Value *, Binding *, bool);
void jn_require_type(Context *, Value *, Type);
const char *jn_type_name(Type);
Value *jn_lookup(Context *, Value *, size_t, Str);
bool jn_has_field(Value *, size_t, Str, bool);
Str *jn_keys(Context *, Value *, bool, size_t *);
void jn_assertions(Context *, Value *);
Env *jn_field_environment(Value *, Str);
Expr *jn_field_body(Value *, Str);
Loc jn_field_loc(Value *, Str);
Value *jn_object(Context *, Layer *);
void jn_add_entry(Context *, Layer *, Entry);
Value *jn_combine(Context *, Value *, Value *);
Value *jn_parse_json_data(Context *, Str);
Value *jn_parse_yaml_data(Context *, Str);
Value *jn_digest(Context *, const char *, Str);
Value *jn_init_std(Context *);
Value *jn_builtin_apply(Context *, Value *, Env *);
Value *jn_std_call(Context *, const char *, Value **, size_t);
Value *jn_native_apply(Context *, Native *, Env *);
Value *jn_load_import(Context *, const char *, Str, Str);
Env *jn_file_env(Context *, const char *);
Value *jn_external(Context *, Str);
JsonnetGraph *jn_new_graph(Context *);
void jn_fill_graph(Context *, JsonnetGraph *, Value *, Loc, unsigned);
Str jn_render(Context *, Value *, bool);
int64_t jn_integer(Context *, Value *);
void jn_json_quote(Arena *, Buffer *, Str);
void jn_format_number(char *, size_t, double);
void *jn_grow(Arena *, const void *, size_t used, size_t *cap, size_t width);
#endif
