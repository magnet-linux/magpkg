#ifndef LIBJSONNET_GRAPH_H
#define LIBJSONNET_GRAPH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Value graph extension for the VM configured through libjsonnet.h. */
struct JsonnetVm;
typedef struct JsonnetGraph JsonnetGraph;
typedef struct JsonnetNode JsonnetNode;

typedef struct {
    const char *data;
    size_t size; /* UTF-8 bytes. NUL is permitted and size is authoritative. */
} JsonnetStringView;

typedef enum {
    JSONNET_NODE_NULL,
    JSONNET_NODE_BOOL,
    JSONNET_NODE_NUMBER,
    JSONNET_NODE_STRING,
    JSONNET_NODE_ARRAY,
    JSONNET_NODE_OBJECT
} JsonnetNodeKind;

enum { JSONNET_GRAPH_ATTACH_LOCATIONS = 1u };

typedef struct {
    JsonnetStringView filename, context;
    /* One-based lines and byte columns, end exclusive. Zero means unknown. */
    size_t begin_line, begin_column, end_line, end_column;
} JsonnetOrigin;

typedef struct {
    JsonnetStringView name;
    const JsonnetNode *value;
    const JsonnetOrigin *origin; /* Optional origin of this field binding. */
} JsonnetField;

/*
 * Use normal imports, top-level arguments and evaluation limits. Export
 * visible data eagerly, checking assertions. Functions in the result fail.
 * Shared runtime containers retain identity, including back edges. Separate
 * equal containers stay distinct. Reusing an element thunk reuses its node.
 *
 * filename is NUL-terminated. Input storage is borrowed during the call.
 * flags is zero or a combination of the defined graph flags.
 * error is a required out parameter. Success returns a complete graph and
 * sets *error to NULL. On evaluation failure return NULL and set *error to
 * a diagnostic to be freed with jsonnet_realloc(vm, *error, 0).
 */
JsonnetGraph *jsonnet_evaluate_file_graph(struct JsonnetVm *vm,
                                          const char *filename,
                                          unsigned flags, char **error);
JsonnetGraph *jsonnet_evaluate_snippet_graph(struct JsonnetVm *vm,
                                             const char *filename,
                                             JsonnetStringView source,
                                             unsigned flags, char **error);

/* The graph outlives the VM. All returned nodes, fields, origins, and string
 * storage are immutable and borrowed until jsonnet_graph_destroy(). The
 * root of a successful evaluation is non-NULL, including for Jsonnet null.
 */
void jsonnet_graph_destroy(JsonnetGraph *graph);
const JsonnetNode *jsonnet_graph_root(const JsonnetGraph *graph);
JsonnetNodeKind jsonnet_node_kind(const JsonnetNode *node);
const JsonnetOrigin *jsonnet_node_origin(const JsonnetNode *node); /* nullable */

/* Each typed accessor requires the corresponding node kind. */
int jsonnet_node_bool(const JsonnetNode *node); /* 0 or 1 */
double jsonnet_node_number(const JsonnetNode *node);
JsonnetStringView jsonnet_node_string(const JsonnetNode *node);
size_t jsonnet_array_size(const JsonnetNode *array);
const JsonnetNode *jsonnet_array_at(const JsonnetNode *array, size_t index);
size_t jsonnet_object_size(const JsonnetNode *object);
/* Fields iterate in lexicographic UTF-8 byte order. Both indexed accessors
 * return NULL out of bounds. Lookup returns NULL for an absent field.
 */
const JsonnetField *jsonnet_object_at(const JsonnetNode *object, size_t index);
const JsonnetField *jsonnet_object_find(const JsonnetNode *object,
                                        JsonnetStringView name);

#ifdef __cplusplus
}
#endif
#endif
