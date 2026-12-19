#ifndef NAULA_REPO_FACTS_H
#define NAULA_REPO_FACTS_H

#include <stddef.h>

#include "decide/decide_exchange.h"
#include "naula/home.h"
#include "naula/provider.h"

/** The members of a script's `repo`. */
#define CLI_FACT_COUNT 14u

/**
 * One repo as a script is told of it. `name`, `id` and `org` are what the caller knows, `org` NULL for a repo of no org,
 * whose projects are then not stated either. `home` is the one that serves the true tip and `repository` what its host
 * answers of it; both NULL where no such home was heard, and then all that they would tell is unread.
 */
typedef struct cli_fact_source {
    const char *name;
    const char *id;
    const char *org;
    char *const *org_projects;
    size_t org_project_count;
    const naula_place *home;
    const naula_repository *repository;
} cli_fact_source;

/**
 * Fills `facts` with the members of `repo` in the order the design names them and answers how many: one its host does not
 * state is left out, one that could not be had is DECIDE_FACT_UNREAD. They point into `source` and copy nothing.
 */
size_t cli_repo_facts(const cli_fact_source *source, decide_fact facts[CLI_FACT_COUNT]);

#endif
