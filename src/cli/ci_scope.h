#ifndef NAULA_CI_SCOPE_H
#define NAULA_CI_SCOPE_H

#include <stddef.h>

#include "cJSON.h"
#include "naula/status.h"
#include "repo_file_internal.h"

/** What an input of a shared workflow is; each is a bit, so a place can take more than one. */
typedef enum ci_input_kind {
    CI_INPUT_WORD = 1,
    CI_INPUT_WORDS = 2,
    CI_INPUT_COMMANDS = 4,
    CI_INPUT_SYSTEMS = 8,
    CI_INPUT_NUMBER = 16
} ci_input_kind;

/** An input with the value given or its default, read already as its kind, and where that value is written. */
typedef struct ci_input {
    const char *name;
    ci_input_kind kind;
    const cJSON *value;
    member_path path;
} ci_input;

/**
 * What else than plain values a job may hold: NULL for ci.json, which holds none; for a shared workflow its name in
 * ci.json, whose sources and inputs it may name; for ci.resolved.json no name, and sources that say whose they are.
 */
typedef struct ci_scope {
    const char *shared;
    ci_input *inputs;
    size_t count;
} ci_scope;

/** Lowercase words joined by single hyphens, a letter first, at most 64 characters: a job, an input or a shared workflow. */
int ci_is_name(const char *text);

extern const ci_scope CI_SCOPE_RESOLVED;

int ci_scope_is_shared(const ci_scope *scope);

/**
 * The input `{ "input": <name> }` stands for, NULL for any other `json` and outside a shared workflow. One that is not
 * declared, or is none of `kinds`, is refused.
 */
naula_status ci_scope_find(const ci_scope *scope, const cJSON *json, const member_path *path, unsigned kinds,
                           const ci_input **input, naula_refusal *refusal);

#endif
