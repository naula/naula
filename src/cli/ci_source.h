#ifndef NAULA_CI_SOURCE_H
#define NAULA_CI_SOURCE_H

#include "ci_shared.h"
#include "cli.h"

typedef struct ci_checkout ci_checkout;

/**
 * The repos shared workflows come from, reached as a dependency is: from the first address with a branch that holds the
 * commit, one of the repo the id names. No address is asked before the first one is needed.
 */
typedef struct ci_source {
    const cli_arguments *arguments;
    const char *repository;
    cli_context context;
    int is_open;
    ci_checkout *checkouts;
    size_t checkout_count;
} ci_source;

/** End with ci_source_end. */
void ci_source_start(const cli_arguments *arguments, const char *repository, ci_source *source);

/**
 * The reader of the workflows' files; one its commit does not hold is refused with
 * `ci-shared-missing`, and a commit its confirmed home does not have with `commit-not-on-home`.
 */
ci_shared_reader ci_source_reader(ci_source *source);

/**
 * The folder that holds the files of the workflow's repo at its commit, a checkout of its own for the one run and gone at
 * its end, so a program built in it is never an earlier run's. The source's own, good until it is ended. As it is run, it
 * comes from the confirmed home alone, and one that lacks the commit or does not answer refuses it.
 */
naula_status ci_source_folder(ci_source *source, const ci_shared *shared, const char **folder, naula_refusal *refusal);

void ci_source_end(ci_source *source);

#endif
