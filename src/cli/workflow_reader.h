#ifndef NAULA_WORKFLOW_READER_H
#define NAULA_WORKFLOW_READER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { WORKFLOW_ITEM_LIMIT = 128 };

/** A pointer and a length into the bytes read; the quotes of a quoted word are not part of it. */
typedef struct workflow_word {
    const char *text;
    size_t length;
} workflow_word;

typedef struct workflow_words {
    workflow_word items[WORKFLOW_ITEM_LIMIT];
    size_t count;
    bool present;
} workflow_words;

typedef struct workflow_push_filters {
    workflow_words branches;
    workflow_words branches_ignore;
    workflow_words tags;
    workflow_words tags_ignore;
    workflow_words paths;
    workflow_words paths_ignore;
} workflow_push_filters;

typedef struct workflow_events {
    bool pushes;
    workflow_push_filters push;
} workflow_events;

/**
 * Reads the top-level `on` of a workflow file, in the subset of YAML workflows are written in: a word, a flow list, a block
 * list, or a mapping whose `push` is empty or holds filters, each a word, a flow list or a block list. False for anything
 * else (an anchor, an alias, a merge key, a tab between tokens, a flow mapping, a null, a number or a boolean written
 * as a word, a limit passed), never a guess; `events` is then undefined.
 */
bool workflow_read_events(const uint8_t *bytes, size_t length, workflow_events *events);

#endif
