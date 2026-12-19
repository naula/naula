#ifndef NAULA_CHAIN_ORDER_H
#define NAULA_CHAIN_ORDER_H

#include <stddef.h>

#include "naula/status.h"

/** One repo. `needs` indexes those its repo.json depends on; `blocked` why it is never landed, or NULL. */
typedef struct chain_node {
    const char *name;
    size_t *needs;
    size_t need_count;
    const char *blocked;
    int is_start;
    size_t step;
    int is_waiting_on_blocked;
} chain_node;

/**
 * Sets `step` from 1 (0: not in the chain), the longest way from a repo that needs nothing in the chain. In the chain are
 * the starts and every repo that reaches one through `needs`; with no start, all. `is_waiting_on_blocked` is set on a
 * repo of the chain that needs a blocked repo of the chain, directly or through others. A cycle among repos of the chain
 * is refused `dependency-cycle`, its detail naming them in order and back to the first; an index out of range in `needs`
 * is NAULA_MALFORMED.
 */
naula_status chain_order(chain_node *nodes, size_t count, naula_refusal *refusal);

#endif
