#ifndef NAULA_CHAIN_PROBE_H
#define NAULA_CHAIN_PROBE_H

#include <stddef.h>

#include "naula/status.h"

/** One checkout to probe; `is_without_file` is the answer. */
typedef struct chain_probe {
    const char *path;
    int is_without_file;
    naula_status status;
} chain_probe;

/**
 * Tells the checkouts none of whose remotes leads to a repo.json for certain: its host names the newest commit of the
 * branch custody reads, and the checkout holds that commit, without the file. Most clones of others' repos are told so with
 * one question a remote, many at once, and none of a host's request budget. Whatever is not certain is left to custody.
 * Nothing is fetched into a checkout, and what is checked out there is not looked at.
 */
naula_status chain_probe_all(chain_probe *probes, size_t count);

#endif
