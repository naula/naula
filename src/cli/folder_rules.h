#ifndef NAULA_FOLDER_RULES_H
#define NAULA_FOLDER_RULES_H

#include <stddef.h>

#include "naula/layout_apply.h"
#include "repo_facts.h"

#define FOLDER_NO_RULE ((size_t)-1)

typedef enum folder_question { FOLDER_PLACE = 0, FOLDER_DOWNLOAD = 1 } folder_question;

/**
 * What the rules say to one question: the place of the rule that answers it, FOLDER_NO_RULE where none does. `unread`
 * names the condition whose fact could not be read and that stopped the search at `rule`, which then answers nothing; it
 * is NULL otherwise.
 */
typedef struct folder_answer {
    size_t rule;
    const char *unread;
} folder_answer;

/** The first of `count` rules that answers `question` and holds for a repo with these facts (cli_repo_facts). */
folder_answer folder_rules_ask(const naula_folder_rule *rules, size_t count, folder_question question,
                               const cli_fact *facts, size_t fact_count);

/** Whether the rule names repos by their ids and gives them a folder, and says nothing else. */
int folder_rule_is_list(const naula_folder_rule *rule);

/** The place of `id` among the repos the rule names, `repo_count` where it is not one of them. */
size_t folder_rule_find(const naula_folder_rule *rule, const char *id);

#endif
