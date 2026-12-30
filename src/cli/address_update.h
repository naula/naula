#ifndef NAULA_ADDRESS_UPDATE_H
#define NAULA_ADDRESS_UPDATE_H

#include "cli.h"

/** The newer commits a person said yes to with `--accept-commit`, and which of them an address offered. */
typedef struct accepted_commits {
    const cli_arguments *arguments;
    int is_used[CLI_LIST_LIMIT];
} accepted_commits;

/** What the addresses of a dependency nobody confirms gave: `commit` is empty where nothing may be taken. */
typedef struct address_advance {
    char commit[65];
    size_t count;
    int is_left;
} address_advance;

/** Whether some place of `at` is one whose owner this build can confirm: a number of a provider it has, or a domain. */
int address_update_is_confirmable(const cli_context *context, const naula_reference *reference);

/**
 * The commit a dependency moves to that has addresses alone. Each address is asked for its newest commit and what it says
 * is printed under `title`, but none is taken for being there, however many agree: only one a person said yes to.
 * `is_left` is set where a newer commit stays untaken or an address was silent.
 */
naula_status address_update_find(cli_context *context, const naula_dependency *dependency, const char *title,
                                 accepted_commits *accepted, address_advance *found);

/** Refuses `commit-not-offered` for a yes that no address of any dependency had a use for. */
naula_status address_update_check_used(const accepted_commits *accepted, naula_refusal *refusal);

/** For a dependency whose numbers gave no answer: says that someone else may be at an address of it that still does. */
naula_status address_update_warn_of_a_new_owner(cli_context *context, const naula_dependency *dependency);

/** Writes the address each number answers now in place of an older one, and says so. */
naula_status address_update_follow(naula_dependency *dependency, const naula_resolution *resolution, const char *title,
                                   int *is_changed);

#endif
