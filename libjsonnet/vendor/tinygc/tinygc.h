/*
 * tinygc - a tiny conservative mark-and-sweep garbage collector for C.
 *
 * SPDX-License-Identifier: ISC
 */
#ifndef TINYGC_H
#define TINYGC_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef TINYGC_API
#define TINYGC_API
#endif

#define TINYGC_DEFAULT_THRESHOLD (512u * 1024u)

#define TINYGC_ZERO (1u << 0)
#define TINYGC_NOSCAN (1u << 1)

typedef struct tinygc tinygc_t;

/*
 * Standalone conservative mark-and-sweep garbage collector.
 *
 * tinygc tracks heap allocations and frees unreachable memory when a collection
 * runs. It uses conservative stack/register scanning plus explicit root ranges
 * to find candidate pointers.
 *
 * Features:
 * - Automatic memory management via mark-and-sweep collection.
 * - Conservative stack/register scanning to find roots.
 * - Handles interior pointers.
 * - Supports explicit root registration.
 * - Supports allocation flags for zero-filled and pointer-free objects.
 *
 * Limitations:
 * - Conservative scanning may keep dead memory alive if integers look like
 *   pointers.
 * - Pointers stored only in non-GC memory must be registered as roots; otherwise
 *   they may not keep GC allocations alive.
 * - Not thread-safe; use one collector from one thread.
 * - May not work with compiler optimizations that hide pointers from the stack,
 *   registers, or registered roots.
 * - Objects are never moved and finalizers are not supported.
 */

typedef struct tinygc_stats {
    size_t allocation_count;
    size_t allocated_bytes;
    size_t threshold;
    size_t root_count;
    size_t last_bytes_scanned;
    size_t last_cache_lookups;
    size_t last_cache_hits;
} tinygc_stats_t;

/*
 * Create a collector.
 *
 * stack_bottom must point to a local variable in the oldest stack frame that
 * will use this collector, usually main. Passing NULL fails and returns NULL.
 *
 *     void *stack_anchor = NULL;
 *     tinygc_t *gc = tinygc_create(&stack_anchor);
 */
TINYGC_API tinygc_t *tinygc_create(void *stack_bottom);

/* Free all tracked allocations and destroy the collector itself. */
TINYGC_API void tinygc_destroy(tinygc_t *gc);

/* Allocate uninitialized memory managed by the collector. Returns NULL on OOM. */
TINYGC_API void *tinygc_alloc(tinygc_t *gc, size_t size);

/* Allocate memory with TINYGC_ZERO and/or TINYGC_NOSCAN. Returns NULL on OOM. */
TINYGC_API void *tinygc_alloc_flags(tinygc_t *gc, size_t size, unsigned flags);

/* Duplicate a C string into collector-managed memory. Returns NULL on OOM. */
TINYGC_API char *tinygc_strdup(tinygc_t *gc, const char *str);

/* Force a collection. */
TINYGC_API void tinygc_collect(tinygc_t *gc);

/*
 * Register a memory range as an explicit root.
 *
 * The range [ptr, ptr + size) is scanned for candidate GC pointers during
 * collection. Passing the address of a local/global pointer variable is the
 * usual way to pin an object:
 *
 *     void *object = tinygc_alloc(gc, 128);
 *     tinygc_add_root(gc, &object, sizeof object);
 */
TINYGC_API int tinygc_add_root(tinygc_t *gc, const void *ptr, size_t size);

/* Remove a root by its starting address. Returns 1 if removed, 0 otherwise. */
TINYGC_API int tinygc_remove_root(tinygc_t *gc, const void *ptr);

TINYGC_API size_t tinygc_allocated_bytes(const tinygc_t *gc);
TINYGC_API size_t tinygc_allocation_count(const tinygc_t *gc);
TINYGC_API void tinygc_get_stats(const tinygc_t *gc, tinygc_stats_t *stats);

/* Change the automatic collection threshold. A value of 0 restores the default. */
TINYGC_API void tinygc_set_threshold(tinygc_t *gc, size_t bytes);

/* If enabled, collect before every allocation. Useful for tests. */
TINYGC_API void tinygc_set_stress(tinygc_t *gc, int enabled);

/* If enabled, print collection timing/statistics to stderr. */
TINYGC_API void tinygc_set_print_stats(tinygc_t *gc, int enabled);

#ifdef __cplusplus
}
#endif

#endif /* TINYGC_H */
