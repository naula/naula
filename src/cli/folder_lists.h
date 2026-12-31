#ifndef NAULA_FOLDER_LISTS_H
#define NAULA_FOLDER_LISTS_H

#include "folder_rules.h"
#include "naula/id.h"

/** A repo and the folder it is to lie in, as a rule writes that. `facts` are what cli_repo_facts tells of it. */
typedef struct folder_entry {
    const char *id;
    const char *name;
    const char *folder;
    const cli_fact *facts;
    size_t fact_count;
} folder_entry;

/** KEPT is a repo the rules put into its folder already, UNREAD one whose rule needs a fact nobody could tell. */
typedef enum folder_outcome { FOLDER_KEPT = 0, FOLDER_LISTED = 1, FOLDER_UNREAD = 2 } folder_outcome;

/**
 * Has the file's rules put the repo into its folder, by its id alone. It leaves every other list it is in, and joins the
 * list of that folder, or a new one, before the first rule that says something else of it. Only rules that are lists
 * (folder_rule_is_list) are changed, and one left empty goes.
 */
naula_status folder_lists_put(naula_root_file *file, const folder_entry *entry, folder_outcome *outcome);

#endif
