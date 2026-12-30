#ifndef NAULA_PIN_CONFIRM_H
#define NAULA_PIN_CONFIRM_H

#include "cli.h"

/**
 * Whether a home custody admits for the dependency has its pinned commit on a branch, as any address may serve a commit
 * of its own. Refuses `commit-not-on-home` or `commit-not-in-id` where a home answered and none has it, and answers
 * NAULA_UNREACHABLE where none could be asked.
 */
naula_status pin_confirm(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                         naula_refusal *refusal);

/**
 * For a command about to write `file`: refuses it over the first pin its confirmed home does not have, and warns
 * `pin-unchecked` of each that has a number no host answered for.
 */
naula_status pin_confirm_every(cli_context *context, const naula_repo_file *file, naula_refusal *refusal);

#endif
