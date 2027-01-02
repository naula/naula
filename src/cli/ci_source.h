#ifndef NAULA_CI_SOURCE_H
#define NAULA_CI_SOURCE_H

#include "ci_shared.h"
#include "cli.h"

typedef struct ci_checkout ci_checkout;

/**
 * The repos shared workflows come from, each fetched from the first confirmed home that serves its true tip, which must
 * have the commit on a branch, as what is pinned is run. No host is asked before the first one is needed.
 * An offline run takes what an earlier run on this machine confirmed and fetched, that commit of that id alone.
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
 * `commit-not-on-home` where that home lacks the commit, `home-unheard` or `true-tip-unreadable` where none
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
