#ifndef NAULA_CLI_SYNC_FOLDERS_H
#define NAULA_CLI_SYNC_FOLDERS_H

#include "folder_rules.h"
#include "sync_internal.h"

/**
 * One repo of the run as the rules see it. `org` is the org it is laid out in, NULL for one that is laid out in none or
 * is left as it is: no rule places it, and it has no facts here. `org_folder` is that org's folder and
 * `org_shown` its path by the links alone. `id` is empty for a repo without a `git:` id. `facts` point into `told`, the model and the declaration of the org.
 */
typedef struct sync_subject {
    const naula_org_declaration *org;
    char *org_folder;
    char *org_shown;
    int serves_the_org;
    char id[80];
    const char *name;
    sync_facts told;
    cli_fact facts[CLI_FACT_COUNT];
    size_t fact_count;
} sync_subject;

/** One subject for each repo of the model, in its order, from the answers of the run. Release with sync_subjects_release. */
naula_status sync_subjects_gather(const sync_request *request, sync_model *model, sync_subject **subjects,
                                  naula_refusal *refusal);
void sync_subjects_release(sync_subject *subjects, size_t count);

/** The name of the org the repo is laid out in, empty for one laid out in none. */
const char *sync_subject_org(const sync_subject *subject);

/** What the root's rules say to the question, asking the repo's home for a fact they need and the run does not have. */
naula_status sync_ask_rules(cli_context *context, const sync_request *request, folder_question question,
                            sync_subject *subject, folder_answer *answer);

/**
 * Gives each repo the folder of its link and says whether it is cloned, as the root's `folders` say. A repo whose rule
 * needs a fact nobody could tell is left as it is, reported `facts-unread`. No rule is asked for the folder of an archived
 * repo, nor whether to clone one that is on disk, serves its org or is the one `naula clone` or `naula new` names.
 */
naula_status sync_place_by_rules(cli_context *context, const sync_request *request, sync_model *model,
                                 naula_refusal *refusal);

/** The folder a rule gives as the layout takes it: NULL for the org's own, which a rule writes as `.`. */
const char *sync_folder_of(const sync_request *request, const folder_answer *answer);

#endif
