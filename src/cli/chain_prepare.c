#include "chain_prepare.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chain_clone.h"
#include "check_run.h"
#include "dependency_pin.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "passed_commit.h"
#include "repo_file_edit.h"

#define START_LIMIT 3
#define BRANCH_DIGITS 12

/** An entry of the file that an update moves: `before` is the commit it was pinned at, `name` what a person calls it by. */
typedef struct moved_pin {
    size_t index;
    char *before;
    char *name;
} moved_pin;

/**
 * One repo on its way to an update. `resolution` is what the run read of it, or `fresh` once its home moved since. The
 * file is the one at the start, with the pins set in `file` and not in `written`. `has_moved_on` ends a start whose tip is
 * not the home's any more.
 */
typedef struct preparation {
    cli_context *context;
    const chain_repo *repo;
    const chain_pin *pins;
    size_t pin_count;
    naula_resolution fresh;
    const naula_resolution *resolution;
    chain_clone clone;
    nested_files nested;
    naula_run_result written;
    char mode[8];
    naula_repo_file file;
    moved_pin *moved;
    size_t moved_count;
    int has_moved_on;
    chain_update *update;
} preparation;

typedef enum pin_way { PIN_STAYS_AHEAD = 0, PIN_GOES_FORWARD = 1, PIN_GOES_ASIDE = 2, PIN_IS_UNKNOWN = 3 } pin_way;

#if defined(NAULA_TEST_HOOKS)
static chain_test_hook test_hook;
static void *test_context;

void chain_prepare_test_hook(chain_test_hook hook, void *context) {
    test_hook = hook;
    test_context = context;
}

#define REACH(point)                        \
    do {                                    \
        if (test_hook != NULL) {            \
            test_hook(point, test_context); \
        }                                   \
    } while (0)
#else
#define REACH(point) ((void)0)
#endif

void chain_update_release(chain_update *update) {
    naula_memory_release(update->branch);
    naula_memory_release(update->working_branch);
    naula_memory_release(update->home);
    naula_memory_release(update->url);
    naula_memory_release(update->clone);
    memset(update, 0, sizeof *update);
}

/** Takes `text` over, NULL being a text no memory was left for. */
static naula_status put(char **slot, char *text) {
    naula_memory_release(*slot);
    *slot = text;
    return text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Cuts the `<user>:<password>@` out of every address in `text`, which a host's or git's own words may hold. */
static void hide_credentials(char *text) {
    for (char *at = strstr(text, "://"); at != NULL; at = strstr(at + 3, "://")) {
        char *start = at + 3;
        char *end = start + strcspn(start, " \t\r\n/'\"<>");
        char *host = NULL;
        for (char *each = start; each < end; each++) {
            host = *each == '@' ? each + 1 : host;
        }
        if (host != NULL) {
            memmove(start, host, strlen(host) + 1);
        }
    }
}

/** Forgets what was read at one start, for the next. */
static void release_start(preparation *run) {
    for (size_t index = 0; index < run->moved_count; index++) {
        naula_memory_release(run->moved[index].before);
        naula_memory_release(run->moved[index].name);
    }
    naula_memory_release(run->moved);
    run->moved = NULL;
    run->moved_count = 0;
    naula_run_result_release(&run->written);
    memset(&run->written, 0, sizeof run->written);
    naula_repo_file_release(&run->file);
    memset(&run->file, 0, sizeof run->file);
    run->file.size = sizeof run->file;
}

static naula_status refuse_unserved(const char *label, naula_refusal *refusal) {
    naula_refuse(refusal, "true-tip-unreadable", "run again once a home serving the true tip answers",
                 "no home of %s that serves its true tip answered", label);
    return NAULA_UNREACHABLE;
}

static int is_served(const naula_resolution *resolution) {
    return resolution->state == NAULA_CURRENT && cli_serving_repository(resolution) != NULL;
}

/** Resolves the repo again, for a home that took a push since: custody judges the new tip as it did the old one. */
static naula_status resolve_again(preparation *run, naula_refusal *refusal) {
    const naula_resolution *known = run->resolution;
    naula_reference reference = {sizeof reference, run->repo->id, NULL, known->homes, known->home_count};
    naula_resolution found;
    cli_history_forget_fetches(run->context->history);
    naula_status status = cli_resolve_trusting(run->context, &reference, known->true_tip, &found, refusal);
    if (status == NAULA_OK && !is_served(&found)) {
        status = refuse_unserved(run->repo->id, refusal);
    }
    if (status != NAULA_OK) {
        naula_resolution_release(&found);
        return status;
    }
    naula_resolution_release(&run->fresh);
    run->fresh = found;
    run->resolution = &run->fresh;
    return NAULA_OK;
}

static naula_status open_clone(preparation *run, const char *url, naula_refusal *refusal) {
    if (!cli_clone_url_is_allowed(url)) {
        naula_refuse(refusal, "clone-url-refused", "ask the host for an https clone url",
                     "the home answers no url naula hands to git");
        return NAULA_REFUSED;
    }
    if (run->clone.url != NULL && strcmp(run->clone.url, url) == 0) {
        return NAULA_OK;
    }
    chain_clone_close(&run->clone);
    return chain_clone_open(run->context->cache_directory, url, strlen(run->resolution->true_tip) == 64, &run->clone,
                            refusal);
}

static naula_status say_where(preparation *run, const char *branch) {
    const naula_resolution *resolution = run->resolution;
    chain_update *update = run->update;
    naula_status status = put(&update->home, naula_place_text(&resolution->homes[cli_serving_home(resolution)]));
    status = status == NAULA_OK ? put(&update->working_branch, naula_memory_duplicate_text(branch)) : status;
    status = status == NAULA_OK ? put(&update->url, naula_memory_duplicate_text(run->clone.url)) : status;
    return status == NAULA_OK ? put(&update->clone, naula_memory_duplicate_text(run->clone.path)) : status;
}

/** Fetches the home and reads its file at the tip custody vouches for; a tip it does not know yet ends the start. */
static naula_status read_start(preparation *run, naula_refusal *refusal) {
    const char *branch = NULL;
    chain_update *update = run->update;
    if (!is_served(run->resolution)) {
        return refuse_unserved(run->repo->id, refusal);
    }
    naula_status status = open_clone(run, cli_serving_repository(run->resolution)->clone_url, refusal);
    if (status == NAULA_OK) {
        status = passed_commit_branch(run->context, run->resolution, cli_serving_home(run->resolution), &branch, refusal);
    }
    if (status == NAULA_OK) {
        status = say_where(run, branch);
    }
    if (status == NAULA_OK) {
        status = chain_clone_fetch(&run->clone, refusal);
    }
    if (status == NAULA_OK) {
        status = chain_clone_tip(&run->clone, branch, update->start, refusal);
    }
    run->has_moved_on = status == NAULA_OK && strcmp(update->start, run->resolution->true_tip) != 0;
    if (status != NAULA_OK || run->has_moved_on) {
        return status;
    }
    status = chain_clone_file(&run->clone, update->start, run->mode, &run->written, refusal);
    return status != NAULA_OK ? status
                              : naula_repo_file_parse((const uint8_t *)run->written.output, run->written.output_length,
                                                      &run->file, refusal);
}

static const chain_pin *pin_for(const preparation *run, const naula_dependency *dependency) {
    int is_kept = dependency->reference.id == NULL || nested_is_copied(dependency) ||
                  naula_dependency_pinned(dependency) != NULL;
    for (size_t index = 0; !is_kept && index < run->pin_count; index++) {
        if (strcmp(run->pins[index].id, dependency->reference.id) == 0) {
            return &run->pins[index];
        }
    }
    return NULL;
}

/** Whether `newer` is `older` or holds it, 0 too where the home knows either not. */
static naula_status holds(cli_context *context, const naula_place *home, const char *older, const char *newer, int *is_held,
                          naula_refusal *refusal) {
    size_t count = 0;
    naula_refusal why = cli_fresh_refusal();
    *is_held = strcmp(older, newer) == 0;
    naula_status status =
        *is_held ? NAULA_OK : cli_history_count(context->history, home, older, newer, is_held, &count, &why);
    if (status == NAULA_REFUSED && strcmp(why.code, "missing_commit_or_ref") == 0) {
        *is_held = 0;
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        *refusal = why;
    }
    return status;
}

/** Where the pin would go: only a commit the dependency's development branch holds, and ahead of the one it is at. */
static naula_status find_way(cli_context *context, const naula_dependency *dependency, const char *to,
                             const naula_resolution *resolution, pin_way *way, naula_refusal *refusal) {
    const naula_place *home = &resolution->homes[cli_serving_home(resolution)];
    int is_held = 0;
    *way = PIN_IS_UNKNOWN;
    naula_status status = holds(context, home, to, resolution->true_tip, &is_held, refusal);
    if (status != NAULA_OK || !is_held) {
        return status;
    }
    status = holds(context, home, dependency->commit, to, &is_held, refusal);
    *way = PIN_GOES_FORWARD;
    if (status != NAULA_OK || is_held) {
        return status;
    }
    status = holds(context, home, to, dependency->commit, &is_held, refusal);
    *way = is_held ? PIN_STAYS_AHEAD : PIN_GOES_ASIDE;
    return status;
}

/** Resolves the dependency and finds the pin's way there, from what the run fetched or, where that is older, anew. */
static naula_status weigh_way(preparation *run, const naula_dependency *dependency, const char *to,
                              naula_resolution *resolution, pin_way *way, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    *way = PIN_IS_UNKNOWN;
    for (int attempt = 0; status == NAULA_OK && *way == PIN_IS_UNKNOWN && attempt < 2; attempt++) {
        if (attempt > 0) {
            naula_resolution_release(resolution);
            cli_history_forget_fetches(run->context->history);
        }
        status = pin_resolve(run->context, dependency, resolution, refusal);
        if (status == NAULA_OK && !is_served(resolution)) {
            status = refuse_unserved(dependency->reference.id, refusal);
        }
        if (status == NAULA_OK) {
            status = find_way(run->context, dependency, to, resolution, way, refusal);
        }
    }
    if (status == NAULA_OK && (*way == PIN_IS_UNKNOWN || *way == PIN_GOES_ASIDE)) {
        int is_unknown = *way == PIN_IS_UNKNOWN;
        naula_refuse(refusal, is_unknown ? "pin-not-on-branch" : "pin-aside", "run naula update --chain for a new plan",
                     is_unknown ? "the development branch of %s does not hold %s"
                                : "%s is pinned at a commit that %s does not hold",
                     dependency->reference.id, to);
        status = NAULA_REFUSED;
    }
    return status;
}

static naula_status move_pin(preparation *run, size_t index, const char *to, const naula_resolution *resolution) {
    naula_dependency *dependency = &run->file.dependencies[index];
    int is_wider = 0;
    char *after = naula_memory_duplicate_text(to);
    moved_pin *grown = after == NULL ? NULL : chain_grow(run->moved, run->moved_count, sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(after);
        return NAULA_OUT_OF_MEMORY;
    }
    run->moved = grown;
    grown[run->moved_count++] = (moved_pin){index, dependency->commit, NULL};
    dependency->commit = after;
    return pin_widen(dependency, resolution, &is_wider);
}

/** Sets every pin that goes forward, and names the homes its `at` lacks, which is no update without one. */
static naula_status set_pins(preparation *run, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->file.dependency_count; index++) {
        const naula_dependency *dependency = &run->file.dependencies[index];
        const chain_pin *pin = pin_for(run, dependency);
        naula_resolution resolution;
        pin_way way = PIN_STAYS_AHEAD;
        if (pin == NULL || strcmp(pin->commit, dependency->commit) == 0) {
            continue;
        }
        status = weigh_way(run, dependency, pin->commit, &resolution, &way, refusal);
        if (status == NAULA_OK && way == PIN_GOES_FORWARD) {
            status = move_pin(run, index, pin->commit, &resolution);
        }
        naula_resolution_release(&resolution);
    }
    return status;
}

static int by_text(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

/** The start and each pin set, sorted and once each, one to a line. */
static char *list_pins(const preparation *run, char **lines) {
    char *text = cli_format("%s\n", run->update->start);
    qsort(lines, run->moved_count, sizeof *lines, by_text);
    for (size_t index = 0; text != NULL && index < run->moved_count; index++) {
        if (index == 0 || strcmp(lines[index], lines[index - 1]) != 0) {
            char *longer = cli_format("%s%s\n", text, lines[index]);
            naula_memory_release(text);
            text = longer;
        }
    }
    return text;
}

/** Names the branch by what it starts at and what it sets, so the same update has the same one in every run. */
static naula_status name_branch(preparation *run) {
    char hex[BRANCH_DIGITS + 1];
    size_t made = 0;
    char **lines = naula_memory_allocate(run->moved_count * sizeof *lines);
    naula_status status = lines == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->moved_count; index++) {
        const naula_dependency *dependency = &run->file.dependencies[run->moved[index].index];
        lines[made] = cli_format("%s %s", dependency->reference.id, dependency->commit);
        status = lines[made] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        made += status == NAULA_OK;
    }
    char *text = status == NAULA_OK ? list_pins(run, lines) : NULL;
    if (text != NULL) {
        chain_clone_hash(text, BRANCH_DIGITS, hex);
        status = put(&run->update->branch, cli_format(CHAIN_BRANCH_PREFIX "%s", hex));
    }
    for (size_t index = 0; index < made; index++) {
        naula_memory_release(lines[index]);
    }
    naula_memory_release(lines);
    naula_memory_release(text);
    return text == NULL ? NAULA_OUT_OF_MEMORY : status;
}

static int pins_at(const naula_repo_file *file, const char *id, const char *commit) {
    size_t found = 0;
    for (size_t index = 0; index < file->dependency_count; index++) {
        const naula_dependency *dependency = &file->dependencies[index];
        if (nested_is_copied(dependency) || dependency->reference.id == NULL || strcmp(dependency->reference.id, id) != 0) {
            continue;
        }
        if (strcmp(dependency->commit, commit) != 0) {
            return 0;
        }
        found++;
    }
    return found > 0;
}

/** Whether repo.json at `commit` pins all that this update sets; 0 where it is no file naula reads. */
static naula_status has_pins(const preparation *run, const char *commit, int *has, naula_refusal *refusal) {
    char mode[8];
    naula_run_result written;
    naula_repo_file file;
    naula_refusal why = cli_fresh_refusal();
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    *has = 0;
    naula_status status = chain_clone_file(&run->clone, commit, mode, &written, &why);
    if (status == NAULA_OK) {
        status = naula_repo_file_parse((const uint8_t *)written.output, written.output_length, &file, &why);
        naula_run_result_release(&written);
        *has = status == NAULA_OK;
    }
    for (size_t index = 0; *has && index < run->moved_count; index++) {
        const naula_dependency *dependency = &run->file.dependencies[run->moved[index].index];
        *has = pins_at(&file, dependency->reference.id, dependency->commit);
    }
    naula_repo_file_release(&file);
    if (status == NAULA_OUT_OF_MEMORY || strcmp(why.code, "git-failed") == 0) {
        *refusal = why;
        return status;
    }
    return NAULA_OK;
}

/**
 * What the home's branch of the update's own name is: none, or no commit beyond the start, where `own` stays empty; an
 * update with the pins, at `own`; or anything else, which is foreign.
 */
static naula_status judge_own_branch(preparation *run, char own[65], int *is_foreign, naula_refusal *refusal) {
    const char *start = run->update->start;
    int is_behind = 0;
    int is_ahead = 0;
    int has = 0;
    *is_foreign = 0;
    naula_status status = chain_clone_tip(&run->clone, run->update->branch, own, refusal);
    if (status != NAULA_OK || own[0] == '\0') {
        return status;
    }
    status = naula_git_is_ancestor(run->clone.path, own, start, &is_behind, refusal);
    if (status == NAULA_OK && is_behind) {
        own[0] = '\0';
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = naula_git_is_ancestor(run->clone.path, start, own, &is_ahead, refusal);
    }
    if (status == NAULA_OK && is_ahead) {
        status = has_pins(run, own, &has, refusal);
    }
    *is_foreign = status == NAULA_OK && !has;
    return status;
}

/** Whether `ref` holds a commit that neither the start nor the update at `own`, empty for none, does. */
static naula_status has_work(const preparation *run, const char *ref, const char *own, int *has, naula_refusal *refusal) {
    const char *arguments[] = {"rev-list", "--max-count=1", ref, "--not", run->update->start, own[0] == '\0' ? "--" : own,
                               own[0] == '\0' ? NULL : "--", NULL};
    naula_run_result result;
    naula_status status = chain_clone_git(&run->clone, arguments, &result, refusal);
    if (status == NAULA_OK) {
        *has = result.output_length > 0;
        naula_run_result_release(&result);
    }
    return status;
}

/**
 * Finds another update branch with work on it, and names it as the update's in `*foreign`. Whose commit it is, is never
 * asked: an earlier update of naula's own is made in the user's name as their work is.
 */
static naula_status find_foreign(const preparation *run, const char *own, char **foreign, naula_refusal *refusal) {
    static const char below[] = CHAIN_CLONE_BRANCHES;
    char unmerged[90];
    snprintf(unmerged, sizeof unmerged, "--no-merged=%s", run->update->start);
    const char *arguments[] = {"for-each-ref", "--format=%(refname)", unmerged,
                               CHAIN_CLONE_BRANCHES CHAIN_BRANCH_PREFIX, NULL};
    naula_run_result result;
    naula_status status = chain_clone_git(&run->clone, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (char *line = strtok(result.output, "\r\n"); status == NAULA_OK && *foreign == NULL && line != NULL;
         line = strtok(NULL, "\r\n")) {
        const char *branch = line + sizeof below - 1;
        int has = 0;
        if (strcmp(branch, run->update->branch) != 0) {
            status = has_work(run, line, own, &has, refusal);
        }
        if (status == NAULA_OK && has) {
            *foreign = naula_memory_duplicate_text(branch);
            status = *foreign == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    naula_run_result_release(&result);
    return status;
}

/** Refuses the update with what stopped it, and with the branch a person can finish it on. */
static void refuse_update(const preparation *run, const char *code, const char *why, const char *fix,
                          naula_refusal *refusal) {
    char reason[700];
    snprintf(reason, sizeof reason, "%s", why);
    naula_refuse(refusal, code, fix, "%s; a person can finish it on a branch %s that starts at %.12s", reason,
                 run->update->branch, run->update->start);
}

/** `naula check` on `commit` as a push to the working branch, where it is stricter than on any other. */
static naula_status check_commit(preparation *run, const char *commit, naula_refusal *refusal) {
    const chain_update *update = run->update;
    cli_arguments arguments = *run->context->arguments;
    naula_refusal error = cli_fresh_refusal();
    int is_refused = 0;
    char *ref = cli_format("refs/heads/%s", update->working_branch);
    naula_status status = ref == NULL ? NAULA_OUT_OF_MEMORY : chain_clone_check_out(&run->clone, commit, refusal);
    arguments.repo = run->clone.path;
    arguments.ref = ref;
    arguments.previous = update->start;
    arguments.home = update->home;
    arguments.positional_count = 0;
    arguments.json = 0;
    if (status == NAULA_OK) {
        status = check_first_error(&arguments, &is_refused, &error);
    }
    if (status == NAULA_OK && is_refused) {
        char why[700];
        snprintf(why, sizeof why, "naula check refuses it as a push to %.100s: %s: %.480s", update->working_branch,
                 error.code, error.detail);
        refuse_update(run, "check-failed", why, error.fix, refusal);
        status = NAULA_REFUSED;
    }
    naula_memory_release(ref);
    return status;
}

/**
 * Settles the update by the branches that are there: one that holds work of somebody's stops it, and its own is taken up
 * as it is, once it passes the check. `*is_settled` stays 0 where the update is still to be made.
 */
static naula_status settle_by_branches(preparation *run, int *is_settled, naula_refusal *refusal) {
    chain_update *update = run->update;
    char own[65];
    int is_foreign = 0;
    char *foreign = NULL;
    naula_status status = judge_own_branch(run, own, &is_foreign, refusal);
    if (status == NAULA_OK && !is_foreign) {
        status = find_foreign(run, own, &foreign, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    *is_settled = is_foreign || foreign != NULL || own[0] != '\0';
    if (is_foreign || foreign != NULL) {
        update->prepared = CHAIN_FOREIGN_BRANCH;
        update->commit[0] = '\0';
        return foreign == NULL ? NAULA_OK : put(&update->branch, foreign);
    }
    if (*is_settled) {
        update->prepared = strcmp(update->commit, own) == 0 ? CHAIN_READY : CHAIN_TAKEN_UP;
        snprintf(update->commit, sizeof update->commit, "%s", own);
    }
    return *is_settled && update->prepared == CHAIN_TAKEN_UP ? check_commit(run, own, refusal) : NAULA_OK;
}

/** Refuses a pin whose new commit the dependency's entry cannot be taken with, and learns what each is called. */
static naula_status weigh_pins(preparation *run, naula_refusal *refusal) {
    for (size_t index = 0; index < run->moved_count; index++) {
        moved_pin *moved = &run->moved[index];
        const naula_dependency *dependency = &run->file.dependencies[moved->index];
        naula_refusal why;
        int is_incomplete = 0;
        char *name = NULL;
        naula_status status =
            pin_weigh(run->context, &run->nested, dependency, moved->before, &name, &is_incomplete, &why);
        if (status == NAULA_OK && why.code[0] != '\0') {
            refuse_update(run, why.code, why.detail, why.fix, refusal);
            status = is_incomplete ? NAULA_UNREACHABLE : NAULA_REFUSED;
        }
        if (status != NAULA_OK) {
            naula_memory_release(name);
            return status;
        }
        if (dependency->path != NULL || name == NULL) {
            const char *slash = dependency->path == NULL ? NULL : strrchr(dependency->path, '/');
            const char *called = slash != NULL               ? slash + 1
                                 : dependency->path != NULL ? dependency->path
                                                             : dependency->reference.id;
            status = put(&name, naula_memory_duplicate_text(called));
        }
        moved->name = name;
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static int is_named_before(const preparation *run, size_t index) {
    for (size_t each = 0; each < index; each++) {
        if (strcmp(run->moved[each].name, run->moved[index].name) == 0) {
            return 1;
        }
    }
    return 0;
}

/** `build(deps): update core, standard and java`, in the file's order; NULL when memory ran out. */
static char *write_message(const preparation *run) {
    size_t left = 0;
    for (size_t index = 0; index < run->moved_count; index++) {
        left += !is_named_before(run, index);
    }
    char *text = naula_memory_duplicate_text("build(deps): update ");
    for (size_t index = 0; text != NULL && index < run->moved_count; index++) {
        if (is_named_before(run, index)) {
            continue;
        }
        left--;
        char *longer = cli_format("%s%s%s", text, run->moved[index].name, left > 1 ? ", " : left == 1 ? " and " : "");
        naula_memory_release(text);
        text = longer;
    }
    return text;
}

/**
 * Git with the identity the user's configuration holds and no other: the variables that name an author are those of
 * another commit where a hook started naula, and a name git makes up of the machine's is nobody's.
 */
static naula_status run_as_user(const preparation *run, const char *const *arguments, naula_run_result *result,
                                naula_refusal *refusal) {
    static const char *const variables[] = {"GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_AUTHOR_DATE",
                                            "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL", "GIT_COMMITTER_DATE",
                                            "EMAIL", NULL};
    naula_run_limits limits = {sizeof limits, CHAIN_CLONE_TIME_LIMIT_MILLISECONDS, NULL, NULL};
    return chain_clone_try(&run->clone, arguments, variables, &limits, result, refusal);
}

static naula_status refuse_without_identity(const preparation *run, naula_refusal *refusal) {
    static const char *const identities[] = {"GIT_AUTHOR_IDENT", "GIT_COMMITTER_IDENT"};
    for (size_t index = 0; index < 2; index++) {
        const char *arguments[] = {"-c", "user.useConfigOnly=true", "var", identities[index], NULL};
        naula_run_result result;
        naula_status status = run_as_user(run, arguments, &result, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        int is_known = result.exit_code == 0;
        naula_run_result_release(&result);
        if (!is_known) {
            naula_refuse(refusal, "no-identity", "set user.name and user.email with git config --global",
                         "git is configured with no name and email to commit the update with");
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

/** Writes the blob of the file with the pins moved in it, past every filter and conversion of line ends. */
static naula_status write_blob(const preparation *run, char **blob, naula_refusal *refusal) {
    static const char below[] = "naula-repo.json";
    const char *arguments[] = {"hash-object", "-w", "--no-filters", "--", ".git/naula-repo.json", NULL};
    char *edited = NULL;
    size_t length = 0;
    unsigned long error = 0;
    const uint8_t *bytes = (const uint8_t *)run->written.output;
    char *git = cli_join(run->clone.path, ".git");
    naula_status status = git == NULL ? NAULA_OUT_OF_MEMORY
                                      : repo_file_move_pins(bytes, run->written.output_length, &run->file, &edited,
                                                            &length, refusal);
    if (status == NAULA_OK) {
        status = disk_file_replace(git, below, (const uint8_t *)edited, length, DISK_FOR_NAULA_FILE, &error);
        if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
            naula_refuse(refusal, "clone-unwritable", "check the cache folder can be written",
                         "naula's own clone at %s cannot be written: error %lu", run->clone.path, error);
        }
    }
    if (status == NAULA_OK) {
        status = chain_clone_ask(&run->clone, arguments, blob, refusal);
    }
    naula_memory_release(edited);
    naula_memory_release(git);
    return status;
}

/** Writes the tree of the start with that blob as its repo.json and every other entry as it is. */
static naula_status write_tree(const preparation *run, char **tree, naula_refusal *refusal) {
    char *blob = NULL;
    const char *read[] = {"read-tree", run->update->start, NULL};
    const char *write[] = {"write-tree", NULL};
    naula_status status = write_blob(run, &blob, refusal);
    char *entry = status == NAULA_OK ? cli_format("%s,%s,repo.json", run->mode, blob) : NULL;
    const char *replace[] = {"update-index", "--cacheinfo", entry, NULL};
    if (status == NAULA_OK) {
        status = entry == NULL ? NAULA_OUT_OF_MEMORY : chain_clone_ask(&run->clone, read, NULL, refusal);
    }
    if (status == NAULA_OK) {
        status = chain_clone_ask(&run->clone, replace, NULL, refusal);
    }
    if (status == NAULA_OK) {
        status = chain_clone_ask(&run->clone, write, tree, refusal);
    }
    naula_memory_release(entry);
    naula_memory_release(blob);
    return status;
}

/** Whether the user's configuration signs every commit, which `git commit` follows and `git commit-tree` does not. */
static naula_status is_signing(const preparation *run, int *is_signed, naula_refusal *refusal) {
    const char *arguments[] = {"config", "--type=bool", "--get", "commit.gpgsign", NULL};
    naula_run_result result;
    naula_status status = chain_clone_try(&run->clone, arguments, NULL, NULL, &result, refusal);
    if (status == NAULA_OK) {
        *is_signed = result.exit_code == 0 && strncmp(result.output, "true", 4) == 0;
        naula_run_result_release(&result);
    }
    return status;
}

static naula_status refuse_unsigned(const char *why, naula_refusal *refusal) {
    naula_refuse(refusal, "commit-unsignable", "make git able to sign (user.signingkey, gpg.format), or unset gpgsign",
                 "git is configured to sign every commit and cannot sign the update: %.400s", why);
    return NAULA_REFUSED;
}

/** Makes the commit with git's plumbing, so no hook has a say in it and nothing but the tree given is in it. */
static naula_status write_commit(preparation *run, const char *tree, const char *message, naula_refusal *refusal) {
    const char *arguments[] = {"-c", "user.useConfigOnly=true", "commit-tree", tree, "-p", run->update->start,
                               "-m", message, NULL, NULL};
    int is_signed = 0;
    naula_run_result result;
    naula_status status = is_signing(run, &is_signed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    arguments[8] = is_signed ? "-S" : NULL;
    status = run_as_user(run, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status == NAULA_TIMED_OUT && is_signed ? refuse_unsigned("it waited for over ten minutes", refusal) : status;
    }
    if (result.exit_code == 0) {
        snprintf(run->update->commit, sizeof run->update->commit, "%.*s", (int)strcspn(result.output, "\r\n"),
                 result.output);
    } else if (is_signed) {
        status = refuse_unsigned(result.error, refusal);
    } else {
        cli_git_refusal(arguments, &result, refusal);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status make_commit(preparation *run, naula_refusal *refusal) {
    char *tree = NULL;
    naula_status status = weigh_pins(run, refusal);
    if (status == NAULA_OK) {
        status = refuse_without_identity(run, refusal);
    }
    if (status == NAULA_OK) {
        status = write_tree(run, &tree, refusal);
    }
    char *message = status == NAULA_OK ? write_message(run) : NULL;
    if (status == NAULA_OK) {
        status = message == NULL ? NAULA_OUT_OF_MEMORY : write_commit(run, tree, message, refusal);
    }
    naula_memory_release(message);
    naula_memory_release(tree);
    return status;
}

/**
 * Pushes the commit to the update's branch and to nothing else, whatever the user's configuration pushes along. Git
 * refuses it where the branch holds a commit this one does not, since nothing here forces it.
 */
static naula_status push(const preparation *run, int *is_pushed, naula_refusal *refusal) {
    const chain_update *update = run->update;
    char *refspec = cli_format("%s:refs/heads/%s", update->commit, update->branch);
    const char *arguments[] = {"push", "--porcelain", "--no-verify", "--no-follow-tags", "--no-recurse-submodules",
                               "--end-of-options", update->url, refspec, NULL};
    naula_run_limits limits = {sizeof limits, CHAIN_CLONE_TIME_LIMIT_MILLISECONDS, NULL, NULL};
    naula_run_result result;
    *is_pushed = 0;
    if (refspec == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = chain_clone_try(&run->clone, arguments, NULL, &limits, &result, refusal);
    naula_memory_release(refspec);
    if (status != NAULA_OK) {
        return status;
    }
    *is_pushed = result.exit_code == 0;
    if (!*is_pushed) {
        naula_refuse(refusal, "push-refused", "see that your credential may push there and no rule protects the branch",
                     "%s refused %s: %.700s", update->home, update->branch, result.error);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

/** Whether the home's working branch is no more where the update starts, which it then would never land on. */
static naula_status look_for_a_newer_tip(preparation *run, naula_refusal *refusal) {
    char tip[65];
    naula_status status = cli_remote_tip(run->update->url, run->update->working_branch, tip, refusal);
    run->has_moved_on = status == NAULA_OK && strcmp(tip, run->update->start) != 0;
    return status;
}

/**
 * Pushes, and where that fails reads the home once more: another run may have pushed the same update, a person something
 * under its name, or this push may have arrived though its answer did not.
 */
static naula_status push_or_take_up(preparation *run, naula_refusal *refusal) {
    int is_pushed = 0;
    int is_settled = 0;
    naula_refusal later = cli_fresh_refusal();
    REACH(CHAIN_TEST_PUSHING);
    naula_status status = push(run, &is_pushed, refusal);
    if (is_pushed) {
        REACH(CHAIN_TEST_PUSHED);
        run->update->prepared = CHAIN_READY;
        return NAULA_OK;
    }
    if (status == NAULA_OUT_OF_MEMORY || chain_clone_fetch(&run->clone, &later) != NAULA_OK) {
        return status;
    }
    naula_status settled = settle_by_branches(run, &is_settled, &later);
    if (settled == NAULA_OK && !is_settled) {
        return status;
    }
    if (settled != NAULA_OK) {
        *refusal = later;
    }
    return settled;
}

static naula_status make_update(preparation *run, naula_refusal *refusal) {
    naula_status status = make_commit(run, refusal);
    if (status == NAULA_OK) {
        status = check_commit(run, run->update->commit, refusal);
    }
    if (status == NAULA_OK) {
        REACH(CHAIN_TEST_COMMITTED);
        status = look_for_a_newer_tip(run, refusal);
    }
    return status == NAULA_OK && !run->has_moved_on ? push_or_take_up(run, refusal) : status;
}

static naula_status prepare_once(preparation *run, naula_refusal *refusal) {
    int is_settled = 0;
    run->update->commit[0] = '\0';
    naula_status status = read_start(run, refusal);
    if (status != NAULA_OK || run->has_moved_on) {
        return status;
    }
    status = set_pins(run, refusal);
    if (status != NAULA_OK || run->moved_count == 0) {
        run->update->prepared = CHAIN_NOTHING;
        return status;
    }
    status = name_branch(run);
    if (status == NAULA_OK) {
        status = settle_by_branches(run, &is_settled, refusal);
    }
    return status == NAULA_OK && !is_settled ? make_update(run, refusal) : status;
}

/**
 * Prepares once, and again in a clone taken anew where git failed in an old one though the home answers: an earlier run
 * that was killed, or a disk, left it damaged.
 */
static naula_status prepare_in_whole_clone(preparation *run, naula_refusal *refusal) {
    naula_refusal ignored = cli_fresh_refusal();
    char tip[65];
    naula_status status = prepare_once(run, refusal);
    if (status != NAULA_REFUSED || strcmp(refusal->code, "git-failed") != 0 || run->update->url == NULL) {
        return status;
    }
    naula_status answered = cli_remote_tip(run->update->url, run->update->working_branch, tip, &ignored);
    if (answered != NAULA_OK) {
        naula_refuse(refusal, "fetch-failed", ignored.fix, "%s does not answer: %s", run->update->home, ignored.detail);
        return answered == NAULA_OUT_OF_MEMORY ? answered : NAULA_UNREACHABLE;
    }
    if (run->clone.is_new) {
        return status;
    }
    release_start(run);
    status = chain_clone_renew(&run->clone, refusal);
    return status == NAULA_OK ? prepare_once(run, refusal) : status;
}

static naula_status prepare_from_newest_tip(preparation *run, naula_refusal *refusal) {
    for (int start = 0; start < START_LIMIT; start++) {
        naula_status status = start == 0 ? NAULA_OK : resolve_again(run, refusal);
        if (status == NAULA_OK) {
            status = prepare_in_whole_clone(run, refusal);
        }
        release_start(run);
        if (status != NAULA_OK || !run->has_moved_on) {
            return status;
        }
    }
    naula_refuse(refusal, "tip-moving", "run again once nobody pushes there",
                 "%s of %s took a push each of the %d times the update was made, so nothing was pushed",
                 run->update->working_branch, run->update->home, START_LIMIT);
    return NAULA_REFUSED;
}

naula_status chain_prepare(cli_context *context, const chain_repo *repo, const chain_pin *pins, size_t pin_count,
                           chain_update *update, naula_refusal *refusal) {
    preparation run;
    memset(&run, 0, sizeof run);
    memset(update, 0, sizeof *update);
    run.context = context;
    run.repo = repo;
    run.pins = pins;
    run.pin_count = pin_count;
    run.resolution = &repo->resolution;
    run.fresh.size = sizeof run.fresh;
    run.file.size = sizeof run.file;
    run.update = update;
    naula_status status = prepare_from_newest_tip(&run, refusal);
    if (status != NAULA_OK) {
        hide_credentials(refusal->detail);
        chain_update_release(update);
    }
    nested_files_release(&run.nested);
    chain_clone_close(&run.clone);
    naula_resolution_release(&run.fresh);
    return status;
}
