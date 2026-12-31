#include "folder_lists.h"

#include <string.h>

#include "naula/memory.h"

static folder_answer ask(const naula_root_file *file, const folder_entry *entry) {
    return folder_rules_ask(file->folders, file->folder_count, FOLDER_PLACE, entry->facts, entry->fact_count);
}

static int is_put(const naula_root_file *file, const folder_answer *answer, const char *folder) {
    const char *answered = answer->rule == FOLDER_NO_RULE ? "." : file->folders[answer->rule].folder;
    return answer->unread == NULL && strcmp(answered, folder) == 0;
}

static int is_listed(const naula_root_file *file, const folder_answer *answer) {
    return answer->rule != FOLDER_NO_RULE && folder_rule_is_list(&file->folders[answer->rule]);
}

static void remove_rule(naula_root_file *file, size_t index) {
    naula_folder_rule_release(&file->folders[index]);
    file->folder_count--;
    memmove(&file->folders[index], &file->folders[index + 1], (file->folder_count - index) * sizeof *file->folders);
}

static void take_out(naula_root_file *file, size_t index, const char *id) {
    naula_folder_rule *list = &file->folders[index];
    size_t place = folder_rule_find(list, id);
    size_t after = list->repo_count - place - 1;
    naula_memory_release(list->repo_ids[place]);
    naula_memory_release(list->repo_names[place]);
    memmove(&list->repo_ids[place], &list->repo_ids[place + 1], after * sizeof *list->repo_ids);
    memmove(&list->repo_names[place], &list->repo_names[place + 1], after * sizeof *list->repo_names);
    list->repo_count--;
    if (list->repo_count == 0) {
        remove_rule(file, index);
    }
}

static naula_status insert_list(naula_root_file *file, size_t index, const char *folder) {
    char *copy = naula_memory_duplicate_text(folder);
    naula_folder_rule *grown = naula_memory_reallocate(file->folders, (file->folder_count + 1) * sizeof *grown);
    file->folders = grown == NULL ? file->folders : grown;
    if (copy == NULL || grown == NULL) {
        naula_memory_release(copy);
        return NAULA_OUT_OF_MEMORY;
    }
    memmove(&grown[index + 1], &grown[index], (file->folder_count - index) * sizeof *grown);
    memset(&grown[index], 0, sizeof grown[index]);
    grown[index].folder = copy;
    file->folder_count++;
    return NAULA_OK;
}

static naula_status append(naula_folder_rule *list, const folder_entry *entry) {
    size_t count = list->repo_count + 1;
    char **ids = naula_memory_reallocate(list->repo_ids, count * sizeof *ids);
    list->repo_ids = ids == NULL ? list->repo_ids : ids;
    char **names = naula_memory_reallocate(list->repo_names, count * sizeof *names);
    list->repo_names = names == NULL ? list->repo_names : names;
    char *id = naula_memory_duplicate_text(entry->id);
    char *name = naula_memory_duplicate_text(entry->name);
    if (ids == NULL || names == NULL || id == NULL || name == NULL) {
        naula_memory_release(id);
        naula_memory_release(name);
        return NAULA_OUT_OF_MEMORY;
    }
    ids[count - 1] = id;
    names[count - 1] = name;
    list->repo_count = count;
    return NAULA_OK;
}

/** Joins the folder's list where it stands before `limit`, else a new one behind the lists the file starts with. */
static naula_status join_list(naula_root_file *file, size_t limit, const folder_entry *entry) {
    size_t lists = 0;
    for (size_t index = 0; index < limit && index < file->folder_count; index++) {
        const naula_folder_rule *rule = &file->folders[index];
        if (folder_rule_is_list(rule) && strcmp(rule->folder, entry->folder) == 0) {
            return append(&file->folders[index], entry);
        }
        lists += lists == index && folder_rule_is_list(rule);
    }
    naula_status status = insert_list(file, lists, entry->folder);
    return status == NAULA_OK ? append(&file->folders[lists], entry) : status;
}

naula_status folder_lists_put(naula_root_file *file, const folder_entry *entry, folder_outcome *outcome) {
    folder_answer answer = ask(file, entry);
    *outcome = answer.unread != NULL ? FOLDER_UNREAD : is_put(file, &answer, entry->folder) ? FOLDER_KEPT : FOLDER_LISTED;
    if (*outcome != FOLDER_LISTED) {
        return NAULA_OK;
    }
    while (is_listed(file, &answer)) {
        take_out(file, answer.rule, entry->id);
        answer = ask(file, entry);
    }
    return is_put(file, &answer, entry->folder) ? NAULA_OK : join_list(file, answer.rule, entry);
}
