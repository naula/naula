#ifndef NAULA_WORKFLOW_TRIGGERS_H
#define NAULA_WORKFLOW_TRIGGERS_H

#include <stddef.h>
#include <stdint.h>

typedef enum workflow_start {
    WORKFLOW_STARTS_NOT = 0,
    WORKFLOW_STARTS = 1,
    WORKFLOW_MAY_START = 2,
    WORKFLOW_UNREADABLE = 3
} workflow_start;

/**
 * Whether a push of commits to `branch` starts the workflow of these bytes. WORKFLOW_MAY_START: only some paths do.
 * Reads the top-level `on` alone; whatever it does not know how to read is WORKFLOW_UNREADABLE, never a guess.
 */
workflow_start workflow_starts_on_push(const uint8_t *bytes, size_t length, const char *branch);

#endif
