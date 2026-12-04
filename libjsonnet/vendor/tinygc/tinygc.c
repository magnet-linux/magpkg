/*
 * tinygc - a tiny conservative mark-and-sweep garbage collector for C.
 *
 * Copyright (c) 2025 Andrew Chambers
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "tinygc.h"

#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TINYGC_INITIAL_ALLOCS 256u
#define TINYGC_INITIAL_ROOTS 16u
#define TINYGC_INITIAL_CACHE_SIZE 16u

#define TINYGC_MARK_BIT ((uintptr_t)1u)
#define TINYGC_PTR_MASK (~TINYGC_MARK_BIT)

typedef struct tinygc_entry {
    uintptr_t ptr_and_mark;
    size_t size;
    unsigned flags;
} tinygc_entry_t;

typedef struct tinygc_root {
    const void *ptr;
    size_t size;
} tinygc_root_t;

struct tinygc {
    tinygc_entry_t *allocs;
    size_t alloc_count;
    size_t alloc_capacity;
    tinygc_entry_t **mark_stack;
    size_t mark_stack_capacity;
    size_t allocated_bytes;
    size_t threshold;
    void *stack_bottom;
    uintptr_t heap_min;
    uintptr_t heap_max;

    size_t *cache;
    size_t cache_size;
    size_t cache_mask;

    tinygc_root_t *roots;
    size_t root_count;
    size_t root_capacity;

    int debug_stress;
    int debug_print_stats;

    size_t last_bytes_scanned;
    size_t last_cache_lookups;
    size_t last_cache_hits;
};

typedef struct tinygc_mark_stack {
    tinygc_entry_t **items;
    size_t count;
} tinygc_mark_stack_t;

static void *tinygc_entry_ptr(const tinygc_entry_t *entry)
{
    return (void *)(entry->ptr_and_mark & TINYGC_PTR_MASK);
}

static void tinygc_abort_if_unaligned_entry_ptr(const void *ptr)
{
    if (((uintptr_t)ptr & TINYGC_MARK_BIT) != 0) {
        abort();
    }
}

static bool tinygc_entry_marked(const tinygc_entry_t *entry)
{
    return (entry->ptr_and_mark & TINYGC_MARK_BIT) != 0;
}

static void tinygc_entry_set_marked(tinygc_entry_t *entry, bool marked)
{
    if (marked) {
        entry->ptr_and_mark |= TINYGC_MARK_BIT;
    } else {
        entry->ptr_and_mark &= TINYGC_PTR_MASK;
    }
}

static bool tinygc_entry_noscan(const tinygc_entry_t *entry)
{
    return (entry->flags & TINYGC_NOSCAN) != 0;
}

static uintptr_t tinygc_entry_end(const tinygc_entry_t *entry);

static size_t tinygc_next_power_of_2(size_t value)
{
    size_t power = 1;

    while (power < value && power <= (SIZE_MAX / 2u)) {
        power <<= 1;
    }

    return power;
}

static size_t tinygc_cache_index(const tinygc_t *gc, const void *ptr)
{
    uintptr_t p = (uintptr_t)ptr;

    p ^= p >> 16;
    p *= UINT32_C(0x85ebca6b);
    p ^= p >> 13;
    p *= UINT32_C(0xc2b2ae35);
    p ^= p >> 16;

    return (size_t)p & gc->cache_mask;
}

static bool tinygc_entry_contains(const tinygc_entry_t *entry, uintptr_t target)
{
    uintptr_t start = (uintptr_t)tinygc_entry_ptr(entry);
    uintptr_t end = tinygc_entry_end(entry);

    return target >= start && target < end;
}

static void tinygc_cache_store(tinygc_t *gc, const void *key, size_t index)
{
    if (gc->cache != NULL && gc->cache_size > 0 && index < SIZE_MAX) {
        gc->cache[tinygc_cache_index(gc, key)] = index + 1u;
    }
}

static int tinygc_entry_compare(const void *a, const void *b)
{
    uintptr_t pa = (uintptr_t)tinygc_entry_ptr((const tinygc_entry_t *)a);
    uintptr_t pb = (uintptr_t)tinygc_entry_ptr((const tinygc_entry_t *)b);

    return (pa > pb) - (pa < pb);
}

static uintptr_t tinygc_entry_end(const tinygc_entry_t *entry)
{
    uintptr_t start = (uintptr_t)tinygc_entry_ptr(entry);
    uintptr_t end = start + entry->size;

    return end < start ? UINTPTR_MAX : end;
}

static tinygc_entry_t *tinygc_find_entry(tinygc_t *gc, const void *ptr)
{
    uintptr_t target = (uintptr_t)ptr;
    size_t lo = 0;
    size_t hi = gc->alloc_count;

    if (gc->alloc_count == 0) {
        return NULL;
    }

    if (target < gc->heap_min || target >= gc->heap_max) {
        return NULL;
    }

    if (gc->cache != NULL && gc->cache_size > 0) {
        size_t cached = gc->cache[tinygc_cache_index(gc, ptr)];

        gc->last_cache_lookups++;
        if (cached != 0) {
            size_t index = cached - 1u;

            if (index < gc->alloc_count &&
                tinygc_entry_contains(&gc->allocs[index], target)) {
                gc->last_cache_hits++;
                return &gc->allocs[index];
            }
        }
    }

    while (lo < hi) {
        size_t mid = lo + ((hi - lo) / 2u);
        tinygc_entry_t *entry = &gc->allocs[mid];
        uintptr_t start = (uintptr_t)tinygc_entry_ptr(entry);
        uintptr_t end = tinygc_entry_end(entry);

        if (target < start) {
            hi = mid;
        } else if (target >= end) {
            lo = mid + 1u;
        } else {
            tinygc_cache_store(gc, ptr, mid);
            return entry;
        }
    }

    return NULL;
}

static bool tinygc_reserve_mark_stack(tinygc_t *gc, size_t capacity)
{
    tinygc_entry_t **new_stack = NULL;

    if (gc->mark_stack_capacity >= capacity) {
        return true;
    }

    if (capacity > SIZE_MAX / sizeof(*gc->mark_stack)) {
        return false;
    }

    new_stack = (tinygc_entry_t **)realloc(
        gc->mark_stack,
        capacity * sizeof(*gc->mark_stack)
    );
    if (new_stack == NULL) {
        return false;
    }

    gc->mark_stack = new_stack;
    gc->mark_stack_capacity = capacity;
    return true;
}

static bool tinygc_grow_allocs(tinygc_t *gc)
{
    size_t new_capacity = gc->alloc_capacity == 0
        ? TINYGC_INITIAL_ALLOCS
        : gc->alloc_capacity * 2u;
    tinygc_entry_t *new_allocs = NULL;

    if (new_capacity < gc->alloc_capacity ||
        new_capacity > (SIZE_MAX / sizeof(*gc->allocs))) {
        return false;
    }

    if (!tinygc_reserve_mark_stack(gc, new_capacity)) {
        return false;
    }

    new_allocs = (tinygc_entry_t *)realloc(
        gc->allocs,
        new_capacity * sizeof(*gc->allocs)
    );
    if (new_allocs == NULL) {
        return false;
    }

    gc->allocs = new_allocs;
    gc->alloc_capacity = new_capacity;
    return true;
}

static bool tinygc_add_entry(tinygc_t *gc, void *ptr, size_t size, unsigned flags)
{
    size_t index = 0;

    if (gc->alloc_count == gc->alloc_capacity && !tinygc_grow_allocs(gc)) {
        return false;
    }

    tinygc_abort_if_unaligned_entry_ptr(ptr);

    index = gc->alloc_count;
    gc->allocs[index].ptr_and_mark = (uintptr_t)ptr;
    gc->allocs[index].size = size;
    gc->allocs[index].flags = flags & TINYGC_NOSCAN;
    gc->alloc_count++;
    gc->allocated_bytes += size;

    return true;
}

static void tinygc_sort_allocs(tinygc_t *gc)
{
    if (gc->alloc_count < 2) {
        return;
    }

    qsort(gc->allocs, gc->alloc_count, sizeof(*gc->allocs), tinygc_entry_compare);
}

static void tinygc_rebuild_cache(tinygc_t *gc)
{
    size_t desired_size = gc->alloc_count > TINYGC_INITIAL_CACHE_SIZE
        ? tinygc_next_power_of_2(gc->alloc_count)
        : TINYGC_INITIAL_CACHE_SIZE;

    if (desired_size < TINYGC_INITIAL_CACHE_SIZE) {
        desired_size = TINYGC_INITIAL_CACHE_SIZE;
    }

    if ((gc->cache_size < desired_size ||
         (desired_size <= SIZE_MAX / 4u &&
          gc->cache_size > desired_size * 4u)) &&
        desired_size <= (SIZE_MAX / sizeof(*gc->cache))) {
        size_t *new_cache = (size_t *)realloc(
            gc->cache,
            desired_size * sizeof(*gc->cache)
        );

        if (new_cache != NULL) {
            gc->cache = new_cache;
            gc->cache_size = desired_size;
            gc->cache_mask = desired_size - 1u;
        }
    }

    if (gc->cache == NULL || gc->cache_size == 0) {
        return;
    }

    memset(gc->cache, 0, gc->cache_size * sizeof(*gc->cache));

    for (size_t i = 0; i < gc->alloc_count; i++) {
        void *ptr = tinygc_entry_ptr(&gc->allocs[i]);

        tinygc_cache_store(gc, ptr, i);
    }
}

static void tinygc_update_heap_bounds(tinygc_t *gc)
{
    gc->heap_min = 0;
    gc->heap_max = 0;

    if (gc->alloc_count == 0) {
        return;
    }

    gc->heap_min = (uintptr_t)tinygc_entry_ptr(&gc->allocs[0]);
    gc->heap_max = tinygc_entry_end(&gc->allocs[gc->alloc_count - 1u]);
}

static void tinygc_mark_entry(tinygc_entry_t *entry, tinygc_mark_stack_t *stack)
{
    if (entry == NULL || tinygc_entry_marked(entry)) {
        return;
    }

    tinygc_entry_set_marked(entry, true);
    stack->items[stack->count++] = entry;
}

static uintptr_t tinygc_align_up(uintptr_t value, size_t alignment)
{
    uintptr_t mask = (uintptr_t)alignment - 1u;

    return (value + mask) & ~mask;
}

static uintptr_t tinygc_align_down(uintptr_t value, size_t alignment)
{
    uintptr_t mask = (uintptr_t)alignment - 1u;

    return value & ~mask;
}

/* Conservative stack scanning intentionally reads across object redzones. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((no_sanitize_address))
#endif
static void tinygc_scan_range(
    tinygc_t *gc,
    const void *start,
    const void *end,
    tinygc_mark_stack_t *stack
)
{
    uintptr_t lo = (uintptr_t)start;
    uintptr_t hi = (uintptr_t)end;
    const size_t word_size = sizeof(void *);

    if (lo > hi) {
        uintptr_t tmp = lo;
        lo = hi;
        hi = tmp;
    }

    lo = tinygc_align_up(lo, word_size);
    hi = tinygc_align_down(hi, word_size);

    if (lo >= hi) {
        return;
    }

    gc->last_bytes_scanned += hi - lo;

    while (lo + word_size <= hi) {
        void *candidate = NULL;

        memcpy(&candidate, (const void *)lo, sizeof(candidate));
        if (candidate != NULL &&
            (uintptr_t)candidate >= gc->heap_min &&
            (uintptr_t)candidate < gc->heap_max) {
            tinygc_mark_entry(tinygc_find_entry(gc, candidate), stack);
        }
        lo += word_size;
    }
}

static void tinygc_scan_stack(tinygc_t *gc, tinygc_mark_stack_t *stack)
{
    volatile char marker = 0;

    tinygc_scan_range(gc, (const void *)&marker, gc->stack_bottom, stack);
}

static void tinygc_scan_registers(tinygc_t *gc, tinygc_mark_stack_t *stack)
{
    jmp_buf regs;

    (void)setjmp(regs);
    tinygc_scan_range(gc, &regs, (const char *)&regs + sizeof(regs), stack);
}

static double tinygc_clock_us(void)
{
    return ((double)clock() * 1000000.0) / (double)CLOCKS_PER_SEC;
}

static void tinygc_shrink_tables(tinygc_t *gc)
{
    size_t new_capacity = 0;
    tinygc_entry_t *new_allocs = NULL;
    tinygc_entry_t **new_mark_stack = NULL;

    if (gc->alloc_count > SIZE_MAX / 4u) {
        return;
    }

    if (gc->alloc_capacity <= TINYGC_INITIAL_ALLOCS ||
        gc->alloc_capacity <= gc->alloc_count * 4u) {
        return;
    }

    if (gc->alloc_count > SIZE_MAX / 2u) {
        return;
    }

    new_capacity = gc->alloc_count * 2u;

    if (new_capacity < TINYGC_INITIAL_ALLOCS) {
        new_capacity = TINYGC_INITIAL_ALLOCS;
    }

    if (new_capacity == gc->alloc_capacity) {
        return;
    }

    new_allocs = (tinygc_entry_t *)realloc(
        gc->allocs,
        new_capacity * sizeof(*gc->allocs)
    );
    if (new_allocs == NULL) {
        return;
    }

    gc->allocs = new_allocs;
    gc->alloc_capacity = new_capacity;

    new_mark_stack = (tinygc_entry_t **)realloc(
        gc->mark_stack,
        new_capacity * sizeof(*gc->mark_stack)
    );
    if (new_mark_stack == NULL) {
        return;
    }

    gc->mark_stack = new_mark_stack;
    gc->mark_stack_capacity = new_capacity;
}

tinygc_t *tinygc_create(void *stack_bottom)
{
    tinygc_t *gc = NULL;

    if (stack_bottom == NULL) {
        return NULL;
    }

    gc = (tinygc_t *)calloc(1, sizeof(*gc));
    if (gc == NULL) {
        return NULL;
    }

    gc->threshold = TINYGC_DEFAULT_THRESHOLD;
    gc->stack_bottom = stack_bottom;

    gc->alloc_capacity = TINYGC_INITIAL_ALLOCS;
    gc->allocs = (tinygc_entry_t *)calloc(gc->alloc_capacity, sizeof(*gc->allocs));
    if (gc->allocs == NULL) {
        tinygc_destroy(gc);
        return NULL;
    }

    if (!tinygc_reserve_mark_stack(gc, gc->alloc_capacity)) {
        tinygc_destroy(gc);
        return NULL;
    }

    gc->cache_size = TINYGC_INITIAL_CACHE_SIZE;
    gc->cache_mask = gc->cache_size - 1u;
    gc->cache = (size_t *)calloc(gc->cache_size, sizeof(*gc->cache));
    if (gc->cache == NULL) {
        tinygc_destroy(gc);
        return NULL;
    }

    gc->root_capacity = TINYGC_INITIAL_ROOTS;
    gc->roots = (tinygc_root_t *)calloc(gc->root_capacity, sizeof(*gc->roots));
    if (gc->roots == NULL) {
        tinygc_destroy(gc);
        return NULL;
    }

    return gc;
}

void tinygc_destroy(tinygc_t *gc)
{
    if (gc == NULL) {
        return;
    }

    for (size_t i = 0; i < gc->alloc_count; i++) {
        free(tinygc_entry_ptr(&gc->allocs[i]));
    }

    free(gc->allocs);
    free(gc->mark_stack);
    free(gc->cache);
    free(gc->roots);
    free(gc);
}

static void *tinygc_alloc_impl(tinygc_t *gc, size_t size, unsigned flags)
{
    size_t tracked_size = size == 0 ? 1u : size;
    void *ptr = NULL;
    bool zeroed = (flags & TINYGC_ZERO) != 0;

    if (gc == NULL) {
        return NULL;
    }

    if (gc->debug_stress ||
        gc->allocated_bytes + tracked_size < gc->allocated_bytes ||
        gc->allocated_bytes + tracked_size > gc->threshold) {
        tinygc_collect(gc);
    }

    if (gc->allocated_bytes > SIZE_MAX - tracked_size) {
        return NULL;
    }

    ptr = zeroed ? calloc(1, tracked_size) : malloc(tracked_size);
    if (ptr == NULL) {
        tinygc_collect(gc);
        ptr = zeroed ? calloc(1, tracked_size) : malloc(tracked_size);
    }

    if (ptr == NULL) {
        return NULL;
    }

    if (!tinygc_add_entry(gc, ptr, tracked_size, flags)) {
        free(ptr);
        return NULL;
    }

    return ptr;
}

void *tinygc_alloc(tinygc_t *gc, size_t size)
{
    return tinygc_alloc_impl(gc, size, 0);
}

void *tinygc_alloc_flags(tinygc_t *gc, size_t size, unsigned flags)
{
    return tinygc_alloc_impl(gc, size, flags);
}

char *tinygc_strdup(tinygc_t *gc, const char *str)
{
    size_t len = 0;
    char *copy = NULL;

    if (str == NULL) {
        return NULL;
    }

    len = strlen(str) + 1u;
    copy = (char *)tinygc_alloc_flags(gc, len, TINYGC_NOSCAN);
    if (copy == NULL) {
        return NULL;
    }

    memcpy(copy, str, len);
    return copy;
}

void tinygc_collect(tinygc_t *gc)
{
    tinygc_mark_stack_t stack = {0};
    size_t old_count = 0;
    size_t old_bytes = 0;
    size_t write_pos = 0;
    size_t new_bytes = 0;
    double start_time = 0.0;
    double setup_start = 0.0;
    double setup_time = 0.0;
    double mark_start = 0.0;
    double mark_time = 0.0;
    double sweep_start = 0.0;
    double sweep_time = 0.0;

    if (gc == NULL) {
        return;
    }

    gc->last_bytes_scanned = 0;
    gc->last_cache_lookups = 0;
    gc->last_cache_hits = 0;

    if (gc->alloc_count == 0) {
        return;
    }

    old_count = gc->alloc_count;
    old_bytes = gc->allocated_bytes;

    if (gc->debug_print_stats) {
        start_time = tinygc_clock_us();
        setup_start = start_time;
    }

    tinygc_sort_allocs(gc);
    tinygc_update_heap_bounds(gc);
    tinygc_rebuild_cache(gc);

    if (gc->debug_print_stats) {
        setup_time = tinygc_clock_us() - setup_start;
        mark_start = tinygc_clock_us();
    }

    if (!tinygc_reserve_mark_stack(gc, gc->alloc_count)) {
        return;
    }

    stack.items = gc->mark_stack;

    tinygc_scan_registers(gc, &stack);
    tinygc_scan_stack(gc, &stack);

    for (size_t i = 0; i < gc->root_count; i++) {
        tinygc_root_t *root = &gc->roots[i];

        tinygc_mark_entry(tinygc_find_entry(gc, root->ptr), &stack);
        tinygc_scan_range(gc, root->ptr, (const char *)root->ptr + root->size, &stack);
    }

    while (stack.count > 0) {
        tinygc_entry_t *entry = stack.items[--stack.count];
        void *ptr = tinygc_entry_ptr(entry);

        if (tinygc_entry_noscan(entry)) {
            continue;
        }

        tinygc_scan_range(gc, ptr, (const char *)ptr + entry->size, &stack);
    }

    if (gc->debug_print_stats) {
        mark_time = tinygc_clock_us() - mark_start;
        sweep_start = tinygc_clock_us();
    }

    for (size_t read_pos = 0; read_pos < gc->alloc_count; read_pos++) {
        tinygc_entry_t *entry = &gc->allocs[read_pos];

        if (tinygc_entry_marked(entry)) {
            tinygc_entry_set_marked(entry, false);
            if (write_pos != read_pos) {
                gc->allocs[write_pos] = *entry;
            }
            new_bytes += entry->size;
            write_pos++;
        } else {
            free(tinygc_entry_ptr(entry));
        }
    }

    gc->alloc_count = write_pos;
    gc->allocated_bytes = new_bytes;
    tinygc_update_heap_bounds(gc);
    tinygc_shrink_tables(gc);

    if (gc->allocated_bytes > gc->threshold - (gc->threshold / 4u) &&
        gc->threshold <= (SIZE_MAX / 2u)) {
        gc->threshold *= 2u;
    }

    if (gc->debug_print_stats) {
        double total_time = tinygc_clock_us() - start_time;
        size_t freed_count = old_count - gc->alloc_count;
        size_t freed_bytes = old_bytes - gc->allocated_bytes;
        double cache_hit_rate = 0.0;

        if (total_time <= 0.0) {
            total_time = 1.0;
        }

        if (gc->last_cache_lookups > 0) {
            cache_hit_rate =
                ((double)gc->last_cache_hits / (double)gc->last_cache_lookups) *
                100.0;
        }

        sweep_time = tinygc_clock_us() - sweep_start;

        fprintf(
            stderr,
            "tinygc: %zu->%zu allocs, %zu->%zu bytes "
            "(freed %zu/%zu), scanned %zu bytes, cache %.1f%% (%zu/%zu), %.0fus "
            "(setup:%.1f%% mark:%.1f%% sweep:%.1f%%)\n",
            old_count,
            gc->alloc_count,
            old_bytes,
            gc->allocated_bytes,
            freed_count,
            freed_bytes,
            gc->last_bytes_scanned,
            cache_hit_rate,
            gc->last_cache_hits,
            gc->last_cache_lookups,
            total_time,
            (setup_time / total_time) * 100.0,
            (mark_time / total_time) * 100.0,
            (sweep_time / total_time) * 100.0
        );
    }
}

int tinygc_add_root(tinygc_t *gc, const void *ptr, size_t size)
{
    tinygc_root_t *new_roots = NULL;
    size_t new_capacity = 0;

    if (gc == NULL || ptr == NULL) {
        return -1;
    }

    if (gc->root_count == gc->root_capacity) {
        new_capacity = gc->root_capacity == 0
            ? TINYGC_INITIAL_ROOTS
            : gc->root_capacity * 2u;

        if (new_capacity < gc->root_capacity ||
            new_capacity > (SIZE_MAX / sizeof(*gc->roots))) {
            return -1;
        }

        new_roots = (tinygc_root_t *)realloc(
            gc->roots,
            new_capacity * sizeof(*gc->roots)
        );
        if (new_roots == NULL) {
            return -1;
        }

        gc->roots = new_roots;
        gc->root_capacity = new_capacity;
    }

    gc->roots[gc->root_count].ptr = ptr;
    gc->roots[gc->root_count].size = size;
    gc->root_count++;

    return 0;
}

int tinygc_remove_root(tinygc_t *gc, const void *ptr)
{
    if (gc == NULL || ptr == NULL) {
        return 0;
    }

    for (size_t i = 0; i < gc->root_count; i++) {
        if (gc->roots[i].ptr == ptr) {
            gc->roots[i] = gc->roots[gc->root_count - 1u];
            gc->root_count--;
            return 1;
        }
    }

    return 0;
}

size_t tinygc_allocated_bytes(const tinygc_t *gc)
{
    return gc == NULL ? 0u : gc->allocated_bytes;
}

size_t tinygc_allocation_count(const tinygc_t *gc)
{
    return gc == NULL ? 0u : gc->alloc_count;
}

void tinygc_get_stats(const tinygc_t *gc, tinygc_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }

    memset(stats, 0, sizeof(*stats));

    if (gc == NULL) {
        return;
    }

    stats->allocation_count = gc->alloc_count;
    stats->allocated_bytes = gc->allocated_bytes;
    stats->threshold = gc->threshold;
    stats->root_count = gc->root_count;
    stats->last_bytes_scanned = gc->last_bytes_scanned;
    stats->last_cache_lookups = gc->last_cache_lookups;
    stats->last_cache_hits = gc->last_cache_hits;
}

void tinygc_set_threshold(tinygc_t *gc, size_t bytes)
{
    if (gc == NULL) {
        return;
    }

    gc->threshold = bytes == 0 ? TINYGC_DEFAULT_THRESHOLD : bytes;
}

void tinygc_set_stress(tinygc_t *gc, int enabled)
{
    if (gc != NULL) {
        gc->debug_stress = enabled != 0;
    }
}

void tinygc_set_print_stats(tinygc_t *gc, int enabled)
{
    if (gc != NULL) {
        gc->debug_print_stats = enabled != 0;
    }
}
