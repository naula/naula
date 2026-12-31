#ifndef NAULA_CI_SOURCE_H
#define NAULA_CI_SOURCE_H

#include "ci_shared.h"
#include "cli.h"

typedef struct ci_checkout ci_checkout;

/**
 * The repos shared workflows come from, each fetched from a confirmed home with a branch that holds the commit and never
 * from an address without a number, as what is pinned is run. No host is asked before the first one is needed.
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
 * The reader of the workflows' files. Refuses `ci-shared-missing` where the commit does not hold the file,
 * `commit-not-on-home` where no confirmed home has the commit, `home-unheard` or `true-tip-unreadable` where none
 * answers and `ci-source-unconfirmed` where no address has a number.
 */
ci_shared_reader ci_source_reader(ci_source *source);

/**
 * The folder that holds the files of the workflow's repo at its commit, a checkout of its own for the one run and gone at
 * its end, so a program built in it is never an earlier run's. The source's own, good until it is ended. Refuses as the
 * reader does.
 */
naula_status ci_source_folder(ci_source *source, const ci_shared *shared, const char **folder, naula_refusal *refusal);

void ci_source_end(ci_source *source);

#endif
