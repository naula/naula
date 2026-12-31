#ifndef NAULA_PIN_CONFIRM_H
#define NAULA_PIN_CONFIRM_H

#include "cli.h"

/**
 * Whether a home custody admits for the dependency has its pinned commit on a branch, as any address may serve a commit
 * of its own. Refuses `commit-not-on-home` or `commit-not-in-id` where a home answered and none has it, and answers
 * NAULA_UNREACHABLE where none could be asked, with what a home or, by the `refusal` handed in, its resolution said.
 */
naula_status pin_confirm(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                         naula_refusal *refusal);

/** pin_confirm, with that home's repo in `*holder`, which lives as long as the resolution. */
naula_status pin_find_holder(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                             const naula_repository **holder, naula_refusal *refusal);

/**
 * For a command about to write `file`, whose own entries are those from `first` on: refuses it over the first of them
 * whose confirmed home does not have the pin, and warns of such an entry before them. Warns `pin-unchecked` of each that
 * has a number and could not be checked.
 */
naula_status pin_confirm_every(cli_context *context, const naula_repo_file *file, size_t first, naula_refusal *refusal);

#endif
