#ifndef NAULA_REPO_FACTS_H
#define NAULA_REPO_FACTS_H

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/provider.h"

#define CLI_FACT_COUNT 14u

/** UNREAD is a fact that could not be had now, which is no answer: absent would say there is none. */
typedef enum cli_fact_kind {
    CLI_FACT_TEXT = 1,
    CLI_FACT_LIST = 2,
    CLI_FACT_NUMBER = 3,
    CLI_FACT_FLAG = 4,
    CLI_FACT_UNREAD = 5
} cli_fact_kind;

/** Only the member its `kind` names is read. */
typedef struct cli_fact {
    const char *name;
    const char *text;
    char *const *list;
    size_t list_count;
    int64_t number;
    int flag;
    cli_fact_kind kind;
} cli_fact;

/**
 * What the facts of one repo are read from. `name`, `id` and `org` are what the caller knows, `org` NULL for a repo of no org,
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
 * Fills `facts` in one fixed order and answers how many: one its host does not state is left out, one that could not be
 * had is CLI_FACT_UNREAD. They point into `source` and copy nothing.
 */
size_t cli_repo_facts(const cli_fact_source *source, cli_fact facts[CLI_FACT_COUNT]);

#endif
