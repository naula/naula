#include <stdio.h>
#include <string.h>

#include "chain.h"
#include "naula/memory.h"
#include "nested.h"
#include "passed_commit.h"

static const char *const NOT_HELD = "its development branch does not hold the commit pinned now";

/** PIN_IS_BESIDE: the target's branch does not hold it, so no commit there is newer. PIN_IS_UNKNOWN: nobody could say. */
typedef enum pin_fate {
    PIN_IS_UNKNOWN = 0,
    PIN_IS_CURRENT = 1,
    PIN_MOVES = 2,
    PIN_STAYS = 3,
    PIN_IS_BESIDE = 4
} pin_fate;

/** A dependency that stays, its texts borrowed. */
typedef struct staying {
    const char *id;
    const char *name;
    chain_staying kind;
    const char *detail;
    const char *folder;
    size_t behind;
} staying;

static int same_text(const char *left, const char *right) {
    return left == right || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

static naula_status copy_text(char **copy, const char *text) {
    *copy = text == NULL ? NULL : naula_memory_duplicate_text(text);
    return text != NULL && *copy == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static const char *last_segment(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

static naula_status add_repo(chain_unmoved *entry, size_t repo) {
    for (size_t index = 0; index < entry->repo_count; index++) {
        if (entry->repos[index] == repo) {
            return NAULA_OK;
        }
    }
    size_t *grown = chain_grow(entry->repos, entry->repo_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    entry->repos = grown;
    grown[entry->repo_count++] = repo;
    return NAULA_OK;
}

static chain_unmoved *find_unmoved(const chain *chain, const staying *what) {
    for (size_t index = 0; index < chain->unmoved_count; index++) {
        chain_unmoved *entry = &chain->unmoved[index];
        if (entry->kind == what->kind && strcmp(entry->id, what->id) == 0 && same_text(entry->detail, what->detail)) {
            return entry;
        }
    }
    return NULL;
}

static naula_status add_unmoved(chain *chain, const staying *what, chain_unmoved **added) {
    chain_unmoved *grown = chain_grow(chain->unmoved, chain->unmoved_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain->unmoved = grown;
    *added = &grown[chain->unmoved_count];
    (*added)->kind = what->kind;
    (*added)->behind = what->behind;
    chain->unmoved_count++;
    naula_status status = copy_text(&(*added)->id, what->id);
    status = status == NAULA_OK ? copy_text(&(*added)->name, what->name) : status;
    status = status == NAULA_OK ? copy_text(&(*added)->detail, what->detail) : status;
    return status == NAULA_OK ? copy_text(&(*added)->folder, what->folder) : status;
}

/** Two repos that check it out under different folders share only its id as a word for it. */
static naula_status list_unmoved(chain *chain, size_t repo, const staying *what) {
    chain_unmoved *entry = find_unmoved(chain, what);
    naula_status status = NAULA_OK;
    if (entry == NULL) {
        status = add_unmoved(chain, what, &entry);
    } else if (!same_text(entry->folder, what->folder)) {
        naula_memory_release(entry->folder);
        status = copy_text(&entry->folder, entry->id);
    }
    if (status != NAULA_OK) {
        return status;
    }
    entry->is_behind_by_several |= entry->behind != what->behind;
    entry->behind = what->behind > entry->behind ? what->behind : entry->behind;
    return add_repo(entry, repo);
}

/** The word `naula update` takes for the dependency: the folder it is checked out in, else its id. */
static const char *word_for(const naula_dependency *dependency, const naula_resolution *resolution) {
    if (dependency->path != NULL) {
        return last_segment(dependency->path);
    }
    int has_name = resolution != NULL && resolution->file.name != NULL;
    return has_name ? naula_repo_file_import_name(&resolution->file) : dependency->reference.id;
}

static const chain_passed *recall(const chain_repo *target, const char *pin) {
    for (size_t index = 0; index < target->passed_count; index++) {
        if (strcmp(target->passed[index].pin, pin) == 0) {
            return &target->passed[index];
        }
    }
    return NULL;
}

/** An answer found for another pin, which is the newest commit that passed whatever pin it was looked for from. */
static const chain_passed *recall_found(const chain_repo *target) {
    for (size_t index = 0; index < target->passed_count; index++) {
        if (target->passed[index].found[0] != '\0' && !target->passed[index].is_of_this_pin) {
            return &target->passed[index];
        }
    }
    return NULL;
}

static naula_status keep(chain_repo *target, const char *pin, const char *found, const char *reason,
                         int is_of_this_pin) {
    chain_passed kept;
    memset(&kept, 0, sizeof kept);
    kept.is_of_this_pin = is_of_this_pin;
    snprintf(kept.pin, sizeof kept.pin, "%s", pin);
    snprintf(kept.found, sizeof kept.found, "%s", found);
    kept.reason = reason == NULL ? NULL : naula_memory_duplicate_text(reason);
    chain_passed *grown =
        kept.reason == NULL ? NULL : chain_grow(target->passed, target->passed_count, sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(kept.reason);
        return NAULA_OUT_OF_MEMORY;
    }
    target->passed = grown;
    grown[target->passed_count++] = kept;
    return NAULA_OK;
}

static naula_status look_for_passed(chain *chain, chain_repo *target, const char *pin, naula_refusal *refusal) {
    passed_commit found;
    naula_status status = passed_commit_find(chain->context, &target->resolution, cli_serving_home(&target->resolution),
                                             pin, &found, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *reason = passed_commit_reason(&found);
    status = keep(target, pin, found.id, reason, found.newest == COMMIT_WITHOUT_CI);
    naula_memory_release(reason);
    passed_commit_release(&found);
    return status;
}

/**
 * The newest commit of `target` that passed and holds `pin`, which its true tip holds and is not.
 *
 * @implNote The line looked along is the first-parent line of the true tip for every pin, so the newest that passed for
 * one pin is the answer for each pin it holds, and no newer one is there for a pin it does not hold. Only a true tip
 * without CI is looked at anew, since it is taken for a pin that has none either.
 */
static naula_status find_passed(chain *chain, chain_repo *target, const char *pin, const chain_passed **passed,
                                naula_refusal *refusal) {
    const chain_passed *other = recall(target, pin) == NULL ? recall_found(target) : NULL;
    naula_status status = NAULA_OK;
    if (other != NULL) {
        const naula_place *home = &target->resolution.homes[cli_serving_home(&target->resolution)];
        size_t count = 0;
        int holds = 0;
        status = cli_history_count(chain->context->history, home, pin, other->found, &holds, &count, refusal);
        if (status == NAULA_OK) {
            status = keep(target, pin, holds && count > 0 ? other->found : "", other->reason, 0);
        }
    } else if (recall(target, pin) == NULL) {
        status = look_for_passed(chain, target, pin, refusal);
    }
    *passed = recall(target, pin);
    return status;
}

/** How far `resolution`'s true tip is ahead of `pin`; `*holds` is 0 where it does not hold it. */
static naula_status count_behind(const chain *chain, const naula_resolution *resolution, const char *pin, int *holds,
                                 size_t *count, naula_refusal *refusal) {
    *holds = strcmp(pin, resolution->true_tip) == 0;
    *count = 0;
    return *holds ? NAULA_OK
                  : cli_history_count(chain->context->history, &resolution->homes[cli_serving_home(resolution)], pin,
                                      resolution->true_tip, holds, count, refusal);
}

static naula_status say_unread(const chain *chain, const char *id, const naula_refusal *refusal, char **why) {
    *why = chain_reason(chain->context, id, refusal);
    return *why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Whether the file states the entry's repo in the same place at the same commit. */
static int holds_entry(const naula_repo_file *file, const naula_dependency *wanted) {
    for (size_t index = 0; index < file->dependency_count; index++) {
        const naula_dependency *entry = &file->dependencies[index];
        if (entry->reference.id != NULL && strcmp(entry->reference.id, wanted->reference.id) == 0 &&
            strcmp(entry->commit, wanted->commit) == 0 && same_text(entry->path, wanted->path)) {
            return 1;
        }
    }
    return 0;
}

/**
 * Whether the target's newest commit moved a pin within the chain since `pin`, as one an earlier run landed did: a repo
 * still at `pin` then lacks what the chain carries, though the target itself has nothing left to move.
 */
static naula_status carried_since(const chain *chain, const chain_repo *target, const char *pin, int *is_so,
                                  naula_refusal *refusal) {
    const naula_history *history = cli_history_reader(chain->context->history);
    const naula_place *home = &target->resolution.homes[cli_serving_home(&target->resolution)];
    const naula_repo_file *newest = &target->resolution.file;
    naula_refusal ignored = cli_fresh_refusal();
    naula_repo_file before;
    uint8_t *bytes = NULL;
    size_t length = 0;
    memset(&before, 0, sizeof before);
    before.size = sizeof before;
    *is_so = 0;
    naula_status status = history->read_file(history->context, home, pin, "repo.json", &bytes, &length, refusal);
    if (status == NAULA_OK && naula_repo_file_parse_past(bytes, length, &before, &ignored) == NAULA_OUT_OF_MEMORY) {
        status = NAULA_OUT_OF_MEMORY;
    } else if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_file_or_ref") == 0) {
        status = NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && !*is_so && index < newest->dependency_count; index++) {
        const naula_dependency *entry = &newest->dependencies[index];
        size_t other = entry->reference.id == NULL ? chain->repo_count : chain_find(chain, entry->reference.id);
        *is_so = other < chain->repo_count && chain->repos[other].is_in_chain && !holds_entry(&before, entry);
    }
    naula_repo_file_release(&before);
    naula_memory_release(bytes);
    return status;
}

/**
 * What becomes of a pin to a repo of the chain, with the reason in `why` where it stays: it waits for a target that moves
 * itself, else goes to what passed in one the chain starts from or an earlier run of it landed. A pin beside the target's
 * branch stays in any case.
 */
static naula_status weigh_target(chain *chain, const naula_dependency *dependency, size_t index, pin_fate *fate,
                                 char to[65], char **why) {
    chain_repo *target = &chain->repos[index];
    int is_source = target->is_start || !chain->has_starts;
    naula_refusal refusal = cli_fresh_refusal();
    const chain_passed *passed = NULL;
    size_t count = 0;
    int holds = 0;
    *why = NULL;
    *fate = PIN_IS_UNKNOWN;
    to[0] = '\0';
    naula_status status = count_behind(chain, &target->resolution, dependency->commit, &holds, &count, &refusal);
    if (status == NAULA_OK && !is_source && holds && count > 0 && target->move_count == 0 && target->is_in_chain) {
        status = carried_since(chain, target, dependency->commit, &is_source, &refusal);
    }
    if (status == NAULA_OK && holds && count > 0 && target->move_count == 0 && is_source) {
        status = find_passed(chain, target, dependency->commit, &passed, &refusal);
    }
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : say_unread(chain, target->id, &refusal, why);
    }
    if (!holds) {
        *fate = PIN_IS_BESIDE;
        *why = cli_format("%s", NOT_HELD);
        return *why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    *fate = PIN_IS_CURRENT;
    if (target->move_count > 0) {
        *fate = PIN_MOVES;
    } else if (passed != NULL && passed->found[0] != '\0') {
        *fate = PIN_MOVES;
        snprintf(to, 65, "%s", passed->found);
    } else if (passed != NULL) {
        *fate = PIN_STAYS;
        *why = cli_format("no newer commit passed CI (%s)", passed->reason);
        return *why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return NAULA_OK;
}

static naula_status add_move(chain_repo *repo, size_t dependency, size_t target, const char *to) {
    const naula_dependency *entry = &repo->resolution.file.dependencies[dependency];
    chain_move *grown = chain_grow(repo->moves, repo->move_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    repo->moves = grown;
    chain_move *added = &grown[repo->move_count++];
    added->target = target;
    added->dependency = dependency;
    added->path = entry->path;
    snprintf(added->from, sizeof added->from, "%s", entry->commit);
    snprintf(added->to, sizeof added->to, "%s", to);
    return NAULA_OK;
}

static naula_status add_need(chain_repo *repo, size_t target) {
    size_t *grown = chain_grow(repo->needs, repo->need_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    repo->needs = grown;
    grown[repo->need_count++] = target;
    return NAULA_OK;
}

static chain_outsider *recall_outsider(const chain *chain, const naula_reference *reference, const char *commit) {
    for (size_t index = 0; index < chain->outsider_count; index++) {
        const naula_reference *known = chain->outsiders[index].reference;
        int is_same = strcmp(known->id, reference->id) == 0 && known->at_count == reference->at_count &&
                      strcmp(chain->outsiders[index].commit, commit) == 0;
        for (size_t place = 0; is_same && place < reference->at_count; place++) {
            is_same = cli_reference_names(known, &reference->at[place]);
        }
        if (is_same) {
            return &chain->outsiders[index];
        }
    }
    return NULL;
}

static naula_status resolve_outsider(chain *chain, const naula_dependency *dependency, chain_outsider **outsider) {
    *outsider = recall_outsider(chain, &dependency->reference, dependency->commit);
    if (*outsider != NULL) {
        return NAULA_OK;
    }
    chain_outsider *grown = chain_grow(chain->outsiders, chain->outsider_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain->outsiders = grown;
    *outsider = &grown[chain->outsider_count++];
    (*outsider)->reference = &dependency->reference;
    (*outsider)->commit = dependency->commit;
    naula_refusal refusal = cli_fresh_refusal();
    naula_resolution *resolution = &(*outsider)->resolution;
    naula_status status =
        cli_resolve_trusting(chain->context, &dependency->reference, dependency->commit, resolution, &refusal);
    int is_served = status == NAULA_OK && resolution->state == NAULA_CURRENT && cli_serving_repository(resolution) != NULL;
    if (status == NAULA_OUT_OF_MEMORY || is_served) {
        return is_served ? chain_unheard_home(resolution, &(*outsider)->unheard) : status;
    }
    (*outsider)->unread = status == NAULA_OK ? cli_format("no home serving its true tip answered")
                                             : chain_reason(chain->context, dependency->reference.id, &refusal);
    return (*outsider)->unread == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Lists a dependency the chain does not move where its true tip is ahead, or where nobody can say. */
static naula_status list_where_behind(chain *chain, size_t repo, const naula_dependency *dependency, const char *name,
                                      const naula_resolution *resolution) {
    const char *id = dependency->reference.id;
    naula_refusal refusal = cli_fresh_refusal();
    char *unread = NULL;
    size_t count = 0;
    int holds = 0;
    naula_status status = count_behind(chain, resolution, dependency->commit, &holds, &count, &refusal);
    if (status != NAULA_OK) {
        status = status == NAULA_OUT_OF_MEMORY ? status : say_unread(chain, id, &refusal, &unread);
    }
    if (status == NAULA_OK && unread != NULL) {
        status = chain_note_unread(chain, name, unread);
    }
    if (status != NAULA_OK || (unread == NULL && holds && count == 0)) {
        naula_memory_release(unread);
        return status;
    }
    staying stays = {id, name, CHAIN_STAYS_FOR_A_REASON, unread == NULL ? NOT_HELD : unread, NULL, 0};
    staying behind = {id, name, CHAIN_STAYS_BEHIND, NULL, word_for(dependency, resolution), count};
    status = list_unmoved(chain, repo, unread == NULL && holds ? &behind : &stays);
    naula_memory_release(unread);
    return status;
}

static naula_status list_reason(chain *chain, size_t repo, const char *id, const char *name, const char *reason) {
    staying what = {id, name, CHAIN_STAYS_FOR_A_REASON, reason, NULL, 0};
    return list_unmoved(chain, repo, &what);
}

static naula_status list_unheard(chain *chain, size_t repo, const char *id, const char *name, const char *unheard) {
    char *reason = cli_format("%s, so it may be further ahead", unheard);
    naula_status status = reason == NULL ? NAULA_OUT_OF_MEMORY : list_reason(chain, repo, id, name, reason);
    if (status == NAULA_OK) {
        status = chain_note_unread(chain, name, reason);
    }
    naula_memory_release(reason);
    return status;
}

static naula_status list_outsider(chain *chain, size_t repo, const naula_dependency *dependency) {
    const char *id = dependency->reference.id;
    chain_outsider *outsider = NULL;
    naula_status status = resolve_outsider(chain, dependency, &outsider);
    if (status != NAULA_OK) {
        return status;
    }
    if (outsider->unread != NULL) {
        status = chain_note_unread(chain, word_for(dependency, NULL), outsider->unread);
        return status == NAULA_OK ? list_reason(chain, repo, id, word_for(dependency, NULL), outsider->unread) : status;
    }
    const naula_repository *serving = cli_serving_repository(&outsider->resolution);
    char *name = cli_format("%s/%s", serving->account, serving->name);
    status = name == NULL ? NAULA_OUT_OF_MEMORY
                          : list_where_behind(chain, repo, dependency, name, &outsider->resolution);
    if (status == NAULA_OK && outsider->unheard != NULL) {
        status = list_unheard(chain, repo, id, name, outsider->unheard);
    }
    naula_memory_release(name);
    return status;
}

/** Holds the repo back for what could not be told of one of its pins, the first such being the one that is said. */
static naula_status hold_back(chain *chain, chain_repo *repo, const char *why) {
    naula_status status = chain_note_unread(chain, repo->name, why);
    return status == NAULA_OK && repo->doubt == NULL ? copy_text(&repo->doubt, why) : status;
}

/** Weighs the pin to a repo of the chain that was read. */
static naula_status weigh_member(chain *chain, size_t repo, size_t index, size_t target) {
    const naula_dependency *dependency = &chain->repos[repo].resolution.file.dependencies[index];
    const chain_repo *to_repo = &chain->repos[target];
    pin_fate fate = PIN_IS_UNKNOWN;
    char to[65];
    char *why = NULL;
    naula_status status = weigh_target(chain, dependency, target, &fate, to, &why);
    if (status == NAULA_OK && fate != PIN_IS_BESIDE) {
        status = add_need(&chain->repos[repo], target);
    }
    if (status == NAULA_OK && fate == PIN_MOVES) {
        status = add_move(&chain->repos[repo], index, target, to);
    } else if (status == NAULA_OK && fate == PIN_IS_UNKNOWN) {
        status = hold_back(chain, &chain->repos[repo], why);
    } else if (status == NAULA_OK && why != NULL) {
        chain->repos[repo].has_a_pin_left = 1;
        status = list_reason(chain, repo, to_repo->id, to_repo->name, why);
    } else if (status == NAULA_OK && chain->has_starts && !to_repo->is_start) {
        status = list_where_behind(chain, repo, dependency, to_repo->name, &to_repo->resolution);
    }
    naula_memory_release(why);
    return status;
}

static naula_status weigh_pin(chain *chain, size_t repo, size_t index) {
    const naula_dependency *dependency = &chain->repos[repo].resolution.file.dependencies[index];
    if (dependency->reference.id == NULL) {
        return NAULA_OK;
    }
    size_t target = chain_find_target(chain, dependency);
    if (target == chain->repo_count) {
        return list_outsider(chain, repo, dependency);
    }
    return chain->repos[target].unread != NULL ? add_need(&chain->repos[repo], target)
                                               : weigh_member(chain, repo, index, target);
}

naula_status chain_move_pins(chain *chain, size_t repo) {
    const naula_repo_file *file = &chain->repos[repo].resolution.file;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        const naula_dependency *dependency = &file->dependencies[index];
        if (!nested_is_copied(dependency) && naula_dependency_pinned(dependency) == NULL) {
            status = weigh_pin(chain, repo, index);
        }
    }
    return status;
}

/** Whether the chain would move the pin if no task held it; where that cannot be told, the task holds it all the same. */
static naula_status is_held_back(chain *chain, const naula_dependency *dependency, int *is_held) {
    size_t index = chain_find(chain, dependency->reference.id);
    const chain_repo *target = index < chain->repo_count ? &chain->repos[index] : NULL;
    pin_fate fate = PIN_IS_UNKNOWN;
    char to[65];
    char *why = NULL;
    *is_held = 0;
    if (target == NULL || target->unread != NULL || !target->is_in_chain || (target->move_count > 0 && target->step == 0)) {
        return NAULA_OK;
    }
    naula_status status = weigh_target(chain, dependency, index, &fate, to, &why);
    naula_memory_release(why);
    *is_held = fate == PIN_MOVES || fate == PIN_IS_UNKNOWN;
    return status;
}

/** Adds the target's name to `*names`, which lists what one task holds. */
static naula_status add_held(const chain *chain, const naula_dependency *dependency, char **names) {
    const char *name = chain_called(chain, chain->repos[chain_find(chain, dependency->reference.id)].name);
    char *longer = *names == NULL ? cli_format("%s", name) : cli_format("%s and %s", *names, name);
    naula_memory_release(*names);
    *names = longer;
    return longer == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Takes `reason` over. */
static naula_status add_held_pins(chain *chain, size_t repo, char *reason) {
    chain_left_out *grown = reason == NULL ? NULL : chain_grow(chain->held, chain->held_count, sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(reason);
        return NAULA_OUT_OF_MEMORY;
    }
    chain->held = grown;
    grown[chain->held_count].repo = repo;
    grown[chain->held_count++].reason = reason;
    return NAULA_OK;
}

/** Names what the task of the pin `first` holds in the repo; nothing where an earlier pin named that task. */
static naula_status leave_task(chain *chain, size_t repo, size_t first) {
    const naula_repo_file *file = &chain->repos[repo].resolution.file;
    const char *task = naula_dependency_pinned(&file->dependencies[first]);
    char *names = NULL;
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < first; index++) {
        if (same_text(naula_dependency_pinned(&file->dependencies[index]), task)) {
            return NAULA_OK;
        }
    }
    for (size_t index = first; status == NAULA_OK && index < file->dependency_count; index++) {
        const naula_dependency *dependency = &file->dependencies[index];
        int is_held = 0;
        if (same_text(naula_dependency_pinned(dependency), task)) {
            status = is_held_back(chain, dependency, &is_held);
        }
        if (status == NAULA_OK && is_held) {
            status = add_held(chain, dependency, &names);
        }
    }
    if (status == NAULA_OK && names != NULL) {
        char *reason = cli_format("%s, pinned by %s", names, task);
        int is_held = chain->repos[repo].step > 0 || (chain->repos[repo].would_fail && !chain->repos[repo].is_left_out);
        status = is_held ? add_held_pins(chain, repo, reason) : chain_leave_out(chain, repo, reason);
    }
    naula_memory_release(names);
    return status;
}

naula_status chain_leave_pinned(chain *chain) {
    naula_status status = NAULA_OK;
    for (size_t repo = 0; repo < chain->repo_count; repo++) {
        const naula_repo_file *file = &chain->repos[repo].resolution.file;
        size_t count = chain->repos[repo].unread == NULL ? file->dependency_count : 0;
        for (size_t index = 0; status == NAULA_OK && index < count; index++) {
            if (naula_dependency_pinned(&file->dependencies[index]) != NULL) {
                status = leave_task(chain, repo, index);
            }
        }
    }
    return status;
}

static naula_status list_copy(chain *chain, size_t repo, const naula_dependency *dependency) {
    size_t index = chain_find(chain, dependency->reference.id);
    if (index == chain->repo_count || !chain->repos[index].is_in_chain) {
        return NAULA_OK;
    }
    size_t length = (size_t)(strstr(dependency->path, "/siblings/") - dependency->path);
    char *around = cli_format("%.*s", (int)length, dependency->path);
    if (around == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    staying what = {chain->repos[index].id, chain->repos[index].name, CHAIN_STAYS_COPIED, dependency->path,
                    last_segment(around), 0};
    naula_status status = list_unmoved(chain, repo, &what);
    naula_memory_release(around);
    return status;
}

naula_status chain_list_copies(chain *chain) {
    naula_status status = NAULA_OK;
    for (size_t repo = 0; repo < chain->repo_count; repo++) {
        const naula_repo_file *file = &chain->repos[repo].resolution.file;
        size_t count = chain->repos[repo].unread == NULL ? file->dependency_count : 0;
        for (size_t index = 0; status == NAULA_OK && index < count; index++) {
            const naula_dependency *dependency = &file->dependencies[index];
            if (nested_is_copied(dependency) && naula_dependency_pinned(dependency) == NULL) {
                status = list_copy(chain, repo, dependency);
            }
        }
    }
    return status;
}

static int is_listed(const chain *chain, size_t repo, const char *id) {
    for (size_t index = 0; index < chain->unmoved_count; index++) {
        const chain_unmoved *entry = &chain->unmoved[index];
        for (size_t each = 0; strcmp(entry->id, id) == 0 && each < entry->repo_count; each++) {
            if (entry->repos[each] == repo) {
                return 1;
            }
        }
    }
    return 0;
}

naula_status chain_list_urls(chain *chain) {
    naula_status status = NAULA_OK;
    for (size_t repo = 0; repo < chain->repo_count; repo++) {
        const naula_repo_file *file = &chain->repos[repo].resolution.file;
        size_t count = chain->repos[repo].unread == NULL ? file->dependency_count : 0;
        for (size_t index = 0; status == NAULA_OK && index < count; index++) {
            const naula_dependency *dependency = &file->dependencies[index];
            const char *url = dependency->reference.url;
            if (dependency->reference.id == NULL && naula_dependency_pinned(dependency) == NULL &&
                !is_listed(chain, repo, url)) {
                status = list_reason(chain, repo, url, url, CHAIN_NAMED_BY_URL);
            }
        }
    }
    return status;
}

naula_status chain_list_unproven(chain *chain, size_t repo, const naula_dependency *dependency, const char *reason) {
    size_t known = chain_find(chain, dependency->reference.id);
    naula_status noted = chain_note_unread(chain, cli_dependency_label(dependency), reason);
    if (noted != NAULA_OK) {
        return noted;
    }
    for (size_t index = 0; index < chain->outsider_count; index++) {
        const chain_outsider *outsider = &chain->outsiders[index];
        if (!same_text(outsider->reference->id, dependency->reference.id)) {
            continue;
        }
        if (outsider->unread != NULL) {
            return list_reason(chain, repo, outsider->reference->id, word_for(dependency, NULL), outsider->unread);
        }
        const naula_repository *serving = cli_serving_repository(&outsider->resolution);
        char *name = cli_format("%s/%s", serving->account, serving->name);
        naula_status status =
            name == NULL ? NAULA_OUT_OF_MEMORY : list_reason(chain, repo, outsider->reference->id, name, reason);
        naula_memory_release(name);
        return status;
    }
    const char *label = cli_dependency_label(dependency);
    return list_reason(chain, repo, label, known < chain->repo_count ? chain->repos[known].name : label, reason);
}

void chain_moves_release(chain *chain) {
    for (size_t index = 0; index < chain->repo_count; index++) {
        chain_repo *repo = &chain->repos[index];
        for (size_t each = 0; each < repo->passed_count; each++) {
            naula_memory_release(repo->passed[each].reason);
        }
        naula_memory_release(repo->passed);
        naula_memory_release(repo->moves);
    }
    for (size_t index = 0; index < chain->unmoved_count; index++) {
        chain_unmoved *entry = &chain->unmoved[index];
        naula_memory_release(entry->id);
        naula_memory_release(entry->name);
        naula_memory_release(entry->detail);
        naula_memory_release(entry->folder);
        naula_memory_release(entry->repos);
    }
    for (size_t index = 0; index < chain->outsider_count; index++) {
        naula_resolution_release(&chain->outsiders[index].resolution);
        naula_memory_release(chain->outsiders[index].unread);
        naula_memory_release(chain->outsiders[index].unheard);
    }
    naula_memory_release(chain->unmoved);
    naula_memory_release(chain->outsiders);
}
