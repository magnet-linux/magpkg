#ifndef MAGPKG_EVALUATE_H
#define MAGPKG_EVALUATE_H
#include <libjsonnet_graph.h>
#include <signal.h>

JsonnetGraph *evaluate_manifest(const char *file, const char *expr,
                                const volatile sig_atomic_t *cancel, char **error);
#endif
