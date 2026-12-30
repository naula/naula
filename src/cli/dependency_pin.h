#ifndef NAULA_DEPENDENCY_PIN_H
#define NAULA_DEPENDENCY_PIN_H

#include "cli.h"
#include "nested.h"

/** Whether a home only failed to answer or is gone, which says nothing against the dependency and stops no other. */
int pin_is_silence(naula_status status);
int pin_is_spent(naula_status status, const naula_refusal *refusal);

/**
 * Whether a person has to look at why something was left: a home that was silent, or a repo custody does not vouch for,
 * rather than a name that is merely not there.
 */
int pin_needs_a_look(naula_status status, const naula_refusal *why);

/** Resolves the dependency from the commit it is pinned to; a spent host is named in place of what it left unanswered. */
naula_status pin_resolve(cli_context *context, const naula_dependency *dependency, naula_resolution *resolution,
                         naula_refusal *refusal);

/** Adds every admitted home `at` lacks that cli_is_named_unasked. None is taken out: one that did not answer now may be only down. */
naula_status pin_widen(naula_dependency *dependency, const naula_resolution *resolution, int *is_wider);

/**
 * Why the dependency, pinned at `pinned` before, cannot be pinned as it is now, "" when it can: its file there cannot be
 * read though naula read the one before, or lists no more what its `nested` names. `*name` is the import name that file
 * states, NULL for none. `*is_incomplete` is set where that could not be told for good.
 */
naula_status pin_weigh(cli_context *context, nested_files *files, const naula_dependency *dependency, char *pinned, char **name,
                       int *is_incomplete, naula_refusal *why);

#endif
