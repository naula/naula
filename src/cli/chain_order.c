#include "chain_order.h"

#include <stdint.h>
#include <string.h>

#include "naula/memory.h"

#define DETAIL_LIMIT 900

typedef struct chain_scratch {
    uint8_t *in_chain;
    size_t *pending;
    size_t *queue;
    size_t *first_dependent;
    size_t *dependents;
} chain_scratch;

static void scratch_release(chain_scratch *scratch) {
    naula_memory_release(scratch->in_chain);
    naula_memory_release(scratch->pending);
    naula_memory_release(scratch->queue);
    naula_memory_release(scratch->first_dependent);
    naula_memory_release(scratch->dependents);
}

static naula_status check_indexes(const chain_node *nodes, size_t count, naula_refusal *refusal) {
    for (size_t index = 0; index < count; index++) {
        for (size_t position = 0; position < nodes[index].need_count; position++) {
            if (nodes[index].needs[position] >= count) {
                naula_refuse(refusal, "need-out-of-range", "name only repos of the list",
                             "%s needs repo %zu of only %zu", nodes[index].name, nodes[index].needs[position], count);
                return NAULA_MALFORMED;
            }
        }
    }
    return NAULA_OK;
}

static int is_repeated_need(const chain_node *node, size_t position) {
    for (size_t earlier = 0; earlier < position; earlier++) {
        if (node->needs[earlier] == node->needs[position]) {
            return 1;
        }
    }
    return 0;
}

/** Whether `position` of the repo's needs is an edge inside the chain, the first time its target is listed. */
static int is_chain_edge(const chain_scratch *scratch, const chain_node *node, size_t position) {
    return scratch->in_chain[node->needs[position]] && !is_repeated_need(node, position);
}

static void mark_chain(const chain_node *nodes, size_t count, chain_scratch *scratch) {
    int any_start = 0;
    int changed = 1;
    for (size_t index = 0; index < count; index++) {
        any_start |= nodes[index].is_start != 0;
    }
    for (size_t index = 0; index < count; index++) {
        scratch->in_chain[index] = !any_start || nodes[index].is_start != 0;
    }
    while (any_start && changed) {
        changed = 0;
        for (size_t index = 0; index < count; index++) {
            for (size_t position = 0; position < nodes[index].need_count && !scratch->in_chain[index]; position++) {
                if (scratch->in_chain[nodes[index].needs[position]]) {
                    scratch->in_chain[index] = 1;
                    changed = 1;
                }
            }
        }
    }
}

static naula_status allocate_scratch(size_t count, chain_scratch *scratch) {
    scratch->in_chain = naula_memory_allocate(count);
    scratch->pending = naula_memory_allocate(count * sizeof *scratch->pending);
    scratch->queue = naula_memory_allocate(count * sizeof *scratch->queue);
    scratch->first_dependent = naula_memory_allocate((count + 1) * sizeof *scratch->first_dependent);
    if (scratch->in_chain == NULL || scratch->pending == NULL || scratch->queue == NULL ||
        scratch->first_dependent == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(scratch->first_dependent, 0, (count + 1) * sizeof *scratch->first_dependent);
    return NAULA_OK;
}

/** Counts each repo's dependents and its unplaced needs, then lays the dependents out one run after another. */
static naula_status index_edges(const chain_node *nodes, size_t count, chain_scratch *scratch) {
    size_t edges = 0;
    size_t *fill;
    for (size_t index = 0; index < count; index++) {
        scratch->pending[index] = 0;
        for (size_t position = 0; scratch->in_chain[index] && position < nodes[index].need_count; position++) {
            if (is_chain_edge(scratch, &nodes[index], position)) {
                scratch->pending[index]++;
                scratch->first_dependent[nodes[index].needs[position] + 1]++;
                edges++;
            }
        }
    }
    for (size_t index = 0; index < count; index++) {
        scratch->first_dependent[index + 1] += scratch->first_dependent[index];
    }
    scratch->dependents = naula_memory_allocate((edges + 1) * sizeof *scratch->dependents);
    fill = naula_memory_allocate(count * sizeof *fill);
    if (scratch->dependents == NULL || fill == NULL) {
        naula_memory_release(fill);
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(fill, scratch->first_dependent, count * sizeof *fill);
    for (size_t index = 0; index < count; index++) {
        for (size_t position = 0; scratch->in_chain[index] && position < nodes[index].need_count; position++) {
            if (is_chain_edge(scratch, &nodes[index], position)) {
                scratch->dependents[fill[nodes[index].needs[position]]++] = index;
            }
        }
    }
    naula_memory_release(fill);
    return NAULA_OK;
}

/** A repo waits when one it needs in the chain is blocked or itself waits. */
static void pass_on(chain_node *nodes, size_t placed, size_t dependent) {
    if (nodes[placed].step >= nodes[dependent].step) {
        nodes[dependent].step = nodes[placed].step + 1;
    }
    if (nodes[placed].blocked != NULL || nodes[placed].is_waiting_on_blocked) {
        nodes[dependent].is_waiting_on_blocked = 1;
    }
}

/** Places every repo whose needs are all placed, and returns how many were placed. */
static size_t place_repos(chain_node *nodes, size_t count, chain_scratch *scratch) {
    size_t head = 0;
    size_t tail = 0;
    for (size_t index = 0; index < count; index++) {
        if (scratch->in_chain[index]) {
            nodes[index].step = 1;
            if (scratch->pending[index] == 0) {
                scratch->queue[tail++] = index;
            }
        }
    }
    while (head < tail) {
        size_t placed = scratch->queue[head++];
        for (size_t slot = scratch->first_dependent[placed]; slot < scratch->first_dependent[placed + 1]; slot++) {
            size_t dependent = scratch->dependents[slot];
            pass_on(nodes, placed, dependent);
            if (--scratch->pending[dependent] == 0) {
                scratch->queue[tail++] = dependent;
            }
        }
    }
    return tail;
}

static int is_unplaced_chain_need(const chain_scratch *scratch, size_t need) {
    return scratch->in_chain[need] && scratch->pending[need] != 0;
}

/** The first unplaced need of a repo that has one; every repo left unplaced has. */
static size_t next_in_cycle(const chain_node *node, const chain_scratch *scratch) {
    for (size_t position = 0; position < node->need_count; position++) {
        if (is_unplaced_chain_need(scratch, node->needs[position])) {
            return node->needs[position];
        }
    }
    return 0;
}

static void append_name(char *detail, size_t *length, const char *name, int first) {
    size_t room = DETAIL_LIMIT - *length;
    size_t wanted = strlen(name) + (first ? 0 : strlen(" needs "));
    if (wanted >= room) {
        return;
    }
    if (!first) {
        memcpy(detail + *length, " needs ", strlen(" needs "));
        *length += strlen(" needs ");
    }
    memcpy(detail + *length, name, strlen(name));
    *length += strlen(name);
    detail[*length] = '\0';
}

static size_t lowest_in_cycle(const chain_node *nodes, const chain_scratch *scratch, size_t member) {
    size_t lowest = member;
    for (size_t current = next_in_cycle(&nodes[member], scratch); current != member;
         current = next_in_cycle(&nodes[current], scratch)) {
        lowest = current < lowest ? current : lowest;
    }
    return lowest;
}

/**
 * Walks from the first repo left unplaced along unplaced needs, `count` steps, which lands inside a cycle; names that
 * cycle from its lowest repo, leaving out a repo that only leads into it.
 */
static void refuse_cycle(const chain_node *nodes, size_t count, const chain_scratch *scratch, naula_refusal *refusal) {
    char detail[DETAIL_LIMIT + 1] = "";
    size_t length = 0;
    size_t current = 0;
    size_t cycle_start;
    while (!is_unplaced_chain_need(scratch, current)) {
        current++;
    }
    cycle_start = current;
    for (size_t walked = 0; walked < count; walked++) {
        cycle_start = next_in_cycle(&nodes[cycle_start], scratch);
    }
    cycle_start = lowest_in_cycle(nodes, scratch, cycle_start);
    current = cycle_start;
    do {
        append_name(detail, &length, nodes[current].name, length == 0);
        current = next_in_cycle(&nodes[current], scratch);
    } while (current != cycle_start);
    append_name(detail, &length, nodes[cycle_start].name, 0);
    naula_refuse(refusal, "dependency-cycle", "remove one of the needs that close the circle", "%s", detail);
}

static void clear_order(chain_node *nodes, size_t count) {
    for (size_t index = 0; index < count; index++) {
        nodes[index].step = 0;
        nodes[index].is_waiting_on_blocked = 0;
    }
}

naula_status chain_order(chain_node *nodes, size_t count, naula_refusal *refusal) {
    chain_scratch scratch = {NULL, NULL, NULL, NULL, NULL};
    naula_status status = check_indexes(nodes, count, refusal);
    if (status == NAULA_OK) {
        clear_order(nodes, count);
    }
    if (status != NAULA_OK || count == 0) {
        return status;
    }
    status = allocate_scratch(count, &scratch);
    if (status == NAULA_OK) {
        mark_chain(nodes, count, &scratch);
        status = index_edges(nodes, count, &scratch);
    }
    if (status == NAULA_OK) {
        size_t chain_size = 0;
        for (size_t index = 0; index < count; index++) {
            chain_size += scratch.in_chain[index] != 0;
        }
        if (place_repos(nodes, count, &scratch) != chain_size) {
            refuse_cycle(nodes, count, &scratch, refusal);
            clear_order(nodes, count);
            status = NAULA_REFUSED;
        }
    }
    scratch_release(&scratch);
    return status;
}
