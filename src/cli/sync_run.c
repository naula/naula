#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout_apply_internal.h"
#include "layout_internal.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "repo_file_internal.h"
#include "naula/org.h"
#include "sync_folders.h"
#include "sync_internal.h"
#include "sync_shown.h"
#include "worktrees.h"

static const char *const note_codes[] = {"unadopted", "not-held", "path-outside-root", "suborg-declares-itself"};

void sync_rules_files_release(sync_request *request) {
    for (size_t index = 0; index < request->rules_file_count; index++) {
        naula_memory_release(request->rules_files[index]);
        naula_memory_release(request->rules_contents[index]);
    }
    naula_memory_release(request->rules_files);
    naula_memory_release(request->rules_contents);
    request->rules_files = NULL;
    request->rules_contents = NULL;
    request->rules_file_count = 0;
}

void sync_request_release(sync_request *request) {
    sync_rules_files_release(request);
    naula_memory_release(request->root);
    naula_root_file_release(&request->root_file);
    sync_put_back_release(&request->put_back);
    naula_layout_plan_release(&request->previewed);
    cli_paths_release(&request->shown_writes);
    cli_paths_release(&request->shown_layout);
    memset(request, 0, sizeof *request);
}

static int is_rules_file(const naula_layout_step *step) {
    size_t length = step->path == NULL ? 0 : strlen(step->path);
    return step->kind == NAULA_WRITE_FILE && length >= 10 && strcmp(step->path + length - 10, "/CLAUDE.md") == 0;
}

static naula_status collect_rules_files(sync_request *request, const naula_layout_plan *plan) {
    sync_rules_files_release(request);
    request->rules_files = naula_memory_allocate((plan->step_count + 1) * sizeof *request->rules_files);
    request->rules_contents = naula_memory_allocate((plan->step_count + 1) * sizeof *request->rules_contents);
    if (request->rules_files == NULL || request->rules_contents == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (is_rules_file(step)) {
            char *path = naula_memory_duplicate_text(step->path);
            char *content = naula_memory_duplicate_text(step->content == NULL ? "" : step->content);
            if (path == NULL || content == NULL) {
                naula_memory_release(path);
                naula_memory_release(content);
                return NAULA_OUT_OF_MEMORY;
            }
            request->rules_files[request->rules_file_count] = path;
            request->rules_contents[request->rules_file_count++] = content;
        }
    }
    return NAULA_OK;
}

static naula_status holds_root_file(const char *folder, int *found) {
    char *file = cli_join(folder, ".naula.json");
    if (file == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *found = cli_exists(file);
    naula_memory_release(file);
    return NAULA_OK;
}

/** A file naming no top org lists folders for naula status alone, so its folder is no root to any other command. */
static naula_status names_no_top_org(const char *folder, int *none) {
    naula_root_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_root_file_read(folder, &file, &refusal);
    naula_root_file_release(&file);
    *none = status == NAULA_REFUSED && strcmp(refusal.code, "no-top-org") == 0;
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

naula_status sync_holds_root(const char *folder, int *found) {
    int none = 0;
    naula_status status = holds_root_file(folder, found);
    if (status == NAULA_OK && *found) {
        status = names_no_top_org(folder, &none);
    }
    *found = *found && !none;
    return status;
}

/** Cuts the last segment off `path` in place; 0 when it is a root already. */
static int climb(char *path) {
    char *slash = strrchr(path, '/');
    if (slash == NULL || slash[1] == '\0') {
        return 0;
    }
    *(slash == strchr(path, '/') ? slash + 1 : slash) = '\0';
    return 1;
}

static naula_status find_above(const char *start, naula_status (*holds)(const char *folder, int *found), char **root) {
    *root = naula_memory_duplicate_text(start);
    if (*root == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    int found = 0;
    naula_status status = NAULA_OK;
    do {
        status = holds(*root, &found);
    } while (status == NAULA_OK && !found && climb(*root));
    if (status != NAULA_OK || !found) {
        naula_memory_release(*root);
        *root = NULL;
    }
    return status != NAULA_OK ? status : (found ? NAULA_OK : NAULA_NOT_FOUND);
}

naula_status sync_find_root_above(const char *start, char **root) {
    return find_above(start, sync_holds_root, root);
}

naula_status sync_find_root_file_above(const char *start, char **root) {
    return find_above(start, holds_root_file, root);
}

naula_status sync_find_root(const cli_arguments *arguments, char **root, naula_refusal *refusal) {
    char *start = cli_absolute_path(arguments->root == NULL ? "." : arguments->root);
    if (start == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    if (arguments->root != NULL) {
        int found = 0;
        status = sync_holds_root(start, &found);
        *root = status == NAULA_OK && found ? start : NULL;
        status = status != NAULA_OK ? status : (found ? NAULA_OK : NAULA_NOT_FOUND);
    } else {
        status = sync_find_root_above(start, root);
    }
    if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "not-a-root", "run naula init <folder> <top org home> first, or pass --root",
                     "no .naula.json naming a top org was found at %s or above it", start);
        status = NAULA_REFUSED;
    }
    if (*root != start) {
        naula_memory_release(start);
    }
    return status;
}

static naula_status grow(void **list, size_t count, size_t element) {
    void *grown = naula_memory_reallocate(*list, (count + 1) * element);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *list = grown;
    return NAULA_OK;
}

naula_status sync_root_add_held(naula_root_file *file, const naula_reference *reference) {
    naula_status status = grow((void **)&file->added, file->added_count, sizeof *file->added);
    if (status == NAULA_OK) {
        status = cli_reference_copy(reference, &file->added[file->added_count]);
    }
    file->added_count += status == NAULA_OK;
    return status;
}

naula_status sync_root_add_extra(naula_root_file *file, const naula_reference *reference) {
    naula_status status = grow((void **)&file->extra, file->extra_count, sizeof *file->extra);
    if (status == NAULA_OK) {
        status = grow((void **)&file->extra_orgs, file->extra_count, sizeof *file->extra_orgs);
    }
    if (status == NAULA_OK) {
        status = cli_reference_copy(reference, &file->extra[file->extra_count]);
    }
    if (status == NAULA_OK) {
        file->extra_orgs[file->extra_count++] = NULL;
    }
    return status;
}

naula_status sync_root_drop(naula_root_file *file, const char *name) {
    for (size_t index = 0; index < file->dropped_count; index++) {
        if (strcmp(file->dropped[index], name) == 0) {
            return NAULA_OK;
        }
    }
    char *copy = naula_memory_duplicate_text(name);
    naula_status status = copy == NULL ? NAULA_OUT_OF_MEMORY
                                       : grow((void **)&file->dropped, file->dropped_count, sizeof *file->dropped);
    if (status != NAULA_OK) {
        naula_memory_release(copy);
        return status;
    }
    file->dropped[file->dropped_count++] = copy;
    return NAULA_OK;
}

void sync_root_undrop(naula_root_file *file, const char *name) {
    for (size_t index = 0; index < file->dropped_count; index++) {
        if (strcmp(file->dropped[index], name) == 0) {
            naula_memory_release(file->dropped[index]);
            memmove(&file->dropped[index], &file->dropped[index + 1],
                    (file->dropped_count - index - 1) * sizeof *file->dropped);
            file->dropped_count--;
            return;
        }
    }
}

void sync_root_remove_added(naula_root_file *file, size_t index) {
    cli_reference_release(&file->added[index]);
    memmove(&file->added[index], &file->added[index + 1], (file->added_count - index - 1) * sizeof *file->added);
    file->added_count--;
}

static int is_note(const char *code) {
    for (size_t index = 0; index < sizeof note_codes / sizeof note_codes[0]; index++) {
        if (strcmp(code, note_codes[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int same_words(const char *left, const char *right) {
    return left == NULL || right == NULL ? left == right : strcmp(left, right) == 0;
}

static int reports(const naula_layout_plan *plan, const naula_layout_step *wanted) {
    for (size_t index = 0; plan != NULL && index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_REPORT && strcmp(step->code, wanted->code) == 0 && same_words(step->path, wanted->path) &&
            same_words(step->target, wanted->target) && same_words(step->content, wanted->content)) {
            return 1;
        }
    }
    return 0;
}

/** Prints what the plan leaves alone, without what `said`, the plan before it, already did; NULL for none. */
static void print_reports(const naula_layout_plan *plan, const naula_layout_plan *said) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_REPORT && !reports(said, step)) {
            cli_print_plain_lines_format(stdout, "%s %s: %s%s%s: %s\n",
                                         is_note(step->code) ? "note" : "left-alone", step->code,
                                         step->path == NULL ? "" : step->path, step->target == NULL ? "" : " and ",
                                         step->target == NULL ? "" : step->target,
                                         step->content == NULL ? "" : step->content);
        }
    }
}

static int lists_member(const naula_org_declaration *suborg, const char *id) {
    size_t count = 0;
    char *const *members = naula_org_members(suborg, &count);
    for (size_t index = 0; index < count; index++) {
        if (strcmp(members[index], id) == 0) {
            return 1;
        }
    }
    return 0;
}

/** A sub-org's own declaring repo is the org itself, never a member to list. */
static int declares_an_org(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->org_count; index++) {
        if (naula_id_compare(&model->orgs[index].id, id) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * Spec 8.2.1 rule 2: a repo found in an account only one sub-org holds is that sub-org's already, so sync only
 * proposes its id for the parent's `members` list and never commits it; the person runs `naula org commit`.
 */
static naula_status propose_members(const sync_model *model) {
    for (size_t org = 0; org < model->org_count; org++) {
        const naula_org_declaration *declaration = model->orgs[org].declaration;
        if (declaration == NULL || declaration->suborg_count == 0) {
            continue;
        }
        const naula_org_declaration *levels[] = {declaration};
        naula_org_chain chain = {sizeof chain, levels, 1};
        for (size_t index = 0; index < model->repo_count; index++) {
            const naula_layout_repo *repo = &model->repos[index].layout;
            if (repo->id.kind != NAULA_ID_GIT || repo->home_count == 0 || repo->left_code != NULL ||
                declares_an_org(model, &repo->id)) {
                continue;
            }
            char id[80];
            snprintf(id, sizeof id, "git:%s", repo->id.commit);
            size_t holders = 0;
            for (size_t other = 0; other < model->repo_count; other++) {
                holders += naula_id_compare(&model->repos[other].layout.id, &repo->id) == 0;
            }
            naula_member_query query = {sizeof query, id, repo->homes, repo->home_count, holders > 1};
            naula_membership membership;
            memset(&membership, 0, sizeof membership);
            membership.size = sizeof membership;
            naula_refusal refusal = cli_fresh_refusal();
            naula_status status = naula_org_member_of(&chain, &query, &membership, &refusal);
            if (status == NAULA_OUT_OF_MEMORY) {
                return status;
            }
            if (status == NAULA_OK && membership.suborg != NULL && membership.findings == 0 &&
                !lists_member(membership.suborg, id)) {
                cli_print_plain_lines_format(stdout, "note member-proposed: %s sits in an account only %s holds; to "
                                             "list it, run naula org commit %s %s %s\n",
                                             repo->name == NULL ? id : repo->name, membership.suborg->name,
                                             declaration->name, membership.suborg->name, id);
            }
            if (status == NAULA_OK && (membership.findings & NAULA_MEMBER_MISPLACED) != 0) {
                cli_print_plain_lines_format(stdout, "note member-misplaced: %s is %s's, and is served where %s does "
                                             "not place its repos; only a gated change moves it\n",
                                             repo->name == NULL ? id : repo->name, membership.suborg->name,
                                             membership.suborg->name);
            }
        }
    }
    return NAULA_OK;
}

static int ends_with_checkout(const char *path, const char *ending) {
    size_t length = path == NULL ? 0 : strlen(path);
    size_t ending_length = strlen(ending);
    return length > ending_length && strcmp(path + length - ending_length, ending) == 0;
}

/** Where the plan puts the repo's checkout, `<org folder>/repos/<12 hex>`, as any of its steps names it. */
static char *planned_checkout(const naula_layout_plan *plan, const naula_id *id) {
    char folder[13];
    naula_id_folder(id, folder);
    char ending[24];
    snprintf(ending, sizeof ending, "/repos/%s", folder);
    for (size_t index = 0; folder[0] != '\0' && index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (ends_with_checkout(step->target, ending)) {
            return naula_memory_duplicate_text(step->target);
        }
        if (ends_with_checkout(step->path, ending)) {
            return naula_memory_duplicate_text(step->path);
        }
    }
    return NULL;
}

/**
 * planned_checkout for the repo at `index`, whose folder another repo of its id may be the one to go to: the folder is
 * named from the id alone.
 */
static naula_status planned_checkout_of(const sync_request *request, sync_model *model, const naula_layout_plan *plan,
                                        size_t index, char **checkout, naula_refusal *refusal) {
    *checkout = planned_checkout(plan, &model->repos[index].layout.id);
    if (*checkout == NULL || !sync_shares_its_id(model, index)) {
        return NAULA_OK;
    }
    naula_layout_input input;
    naula_memory_release(*checkout);
    *checkout = NULL;
    naula_status status = sync_input(request, model, &input);
    return status == NAULA_OK ? layout_checkout_of(&input, index, checkout, refusal) : status;
}

static int same_name(const char *left, const char *right) {
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

/** Whether the checkout lies in the folder of the org named `name`: its org folder ends with that name. */
static int is_in_org(const sync_request *request, const naula_org_declaration *top, const char *checkout,
                     const char *name) {
    const char *repos = strstr(checkout + strlen(request->root), "/repos/");
    if (repos == NULL) {
        return 0;
    }
    size_t folder_length = (size_t)(repos - checkout);
    if (folder_length == strlen(request->root)) {
        return top->name != NULL && same_name(top->name, name);
    }
    const char *start = repos;
    while (start > checkout && *(start - 1) != '/') {
        start--;
    }
    return (size_t)(repos - start) == strlen(name) && strncmp(start, name, (size_t)(repos - start)) == 0;
}

/** Whether a run may clone into `checkout`: `sync <org>` and a relink are kept to their org. */
static int may_clone_at(const sync_request *request, const naula_org_declaration *top, const char *checkout) {
    if (request->relink_only) {
        return request->relink_org != NULL && is_in_org(request, top, checkout, request->relink_org);
    }
    return request->org_filter == NULL || is_in_org(request, top, checkout, request->org_filter);
}

static char *parent_of(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? NULL : cli_format("%.*s", (int)(slash - path), path);
}

/**
 * Only a repo naula resolved gets a `naula::` remote: git-remote-naula serves a checkout from the confirmed homes of
 * its file, which a repo placed from its host alone, unadopted or archived, does not have, so its checkout keeps the
 * host's url. A resolved repo with no `at` to keep as its remote's `naula-at` is refused before it is cloned.
 */
static naula_status choose_remote(const sync_repo *repo, int *naula_remote, naula_refusal *refusal) {
    *naula_remote = repo->resolved;
    if (*naula_remote && repo->at_count == 0) {
        naula_refuse(refusal, "at-unknown", "clone the repo by its id with --at <provider>:<number>",
                     "%s was resolved with no place naula could keep as its remote's naula-at", repo->layout.name);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

/**
 * Keeps the `at` the repo was resolved with as the remote's `naula-at`, the one record git-remote-naula reads: a
 * record another consumer of the id wrote never decides where this checkout fetches from or pushes to.
 */
static naula_status record_at(const sync_repo *repo, const char *checkout, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < repo->at_count; index++) {
        const char *arguments[] = {"config", "--add", "remote.origin.naula-at", repo->at[index], NULL};
        naula_run_result result;
        status = cli_git(checkout, arguments, &result, refusal);
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
        }
    }
    return status;
}

static const char *clone_url_of(const sync_repo *repo) {
    const naula_repository *serving = repo->resolved ? cli_serving_repository(&repo->resolution) : NULL;
    return serving != NULL ? serving->clone_url : repo->clone_url;
}

/** What refuses a clone before anything is written, judged alike by a dry run and a real one. */
static naula_status check_clone(const char *root, const sync_repo *repo, const char *checkout, int *naula_remote,
                                naula_refusal *refusal) {
    if (!cli_clone_url_is_allowed(clone_url_of(repo))) {
        naula_refuse(refusal, "clone-url-refused", "ask the host for an https clone url", "%s has no clone url naula uses",
                     repo->layout.name);
        return NAULA_REFUSED;
    }
    char *parent = parent_of(checkout);
    size_t root_length = strlen(root);
    naula_status status = parent == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK && (strncmp(parent, root, root_length) != 0 || parent[root_length] != '/')) {
        naula_refuse(refusal, "path-outside-root", "lay the repo out below the root", "%s is not below the root %s",
                     parent, root);
        status = NAULA_REFUSED;
    }
    naula_memory_release(parent);
    return status == NAULA_OK ? choose_remote(repo, naula_remote, refusal) : status;
}

static naula_status clone_one(const char *root, sync_repo *repo, const char *checkout, naula_refusal *refusal) {
    const char *url = clone_url_of(repo);
    int naula_remote = 0;
    naula_status status = check_clone(root, repo, checkout, &naula_remote, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *parent = parent_of(checkout);
    char *remote = cli_format("naula::git:%s", repo->layout.id.commit);
    size_t root_length = strlen(root);
    status = parent == NULL || remote == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        status = cli_make_folders_below(root, parent + root_length + 1, refusal);
    }
    int development = repo->working_branch != NULL && strcmp(repo->working_branch, "development") == 0;
    const char *with_branch[] = {"clone", "--quiet", "--branch", "development", "--", url, checkout, NULL};
    const char *plain[] = {"clone", "--quiet", "--", url, checkout, NULL};
    const char *rename_remote[] = {"remote", "set-url", "origin", remote, NULL};
    naula_run_result result;
    if (status == NAULA_OK) {
        status = cli_git(NULL, development ? with_branch : plain, &result, refusal);
    }
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
        status = naula_remote ? cli_git(checkout, rename_remote, &result, refusal) : NAULA_OK;
        if (status == NAULA_OK && naula_remote) {
            naula_run_result_release(&result);
        }
    }
    if (status == NAULA_OK && naula_remote) {
        status = record_at(repo, checkout, refusal);
    }
    if (status == NAULA_OK) {
        cli_print_plain_lines_format(stdout, "clone %s %s\n", repo->layout.name, checkout);
    }
    naula_memory_release(parent);
    naula_memory_release(remote);
    return status;
}

#if defined(NAULA_TEST_HOOKS)
/**
 * NAULA_TEST_DIE_AFTER_CHANGES ends the process after that many changes of the root, as a kill would: the root file, a
 * clone and each applied step count one each. The root's lock and an unfinished journal are left behind.
 */
static void count_change_for_test(naula_status status) {
    static unsigned long changes;
    char *last = cli_environment("NAULA_TEST_DIE_AFTER_CHANGES");
    if (status == NAULA_OK && last != NULL && ++changes == strtoul(last, NULL, 10)) {
        _Exit(70);
    }
    naula_memory_release(last);
}
#else
static void count_change_for_test(naula_status status) {
    (void)status;
}
#endif

/**
 * What the applier hands back to a run: where to keep the clone whose worktrees could not be mended, NULL until then, and
 * how many steps changed something.
 */
typedef struct apply_context {
    char **failed_move;
    size_t *changes;
    int is_dry;
} apply_context;

static void say_step(const char *prefix, const naula_layout_step *step) {
    char *text = sync_step_text(step);
    if (text != NULL) {
        cli_print_plain_lines_format(stdout, "%s%s\n", prefix, text);
    }
    naula_memory_release(text);
}

/**
 * One line for each step that changes the disk, said once it is applied, or with `would ` before it by a dry run,
 * which applies nothing. A report step is printed before the plan runs, and a clone whose worktrees could not be mended
 * is named by what comes of it.
 */
static void report_applied(void *context, const naula_layout_step *step, naula_status status) {
    const apply_context *applied = context;
    const char *prefix = applied->is_dry ? "would " : "";
    if (status != NAULA_OK) {
        if (*applied->failed_move == NULL) {
            cli_print_plain_lines_format(stdout, "stopped at %s\n", step->path == NULL ? "(step)" : step->path);
        }
    } else {
        say_step(prefix, step);
    }
    *applied->changes += status == NAULA_OK && step->kind != NAULA_REPORT;
    if (!applied->is_dry) {
        count_change_for_test(status);
    }
}

/** Claude Code's memory banks: `NAULA_MEMORY_BANKS`, else `~/.claude/projects` where it exists, else none. */
static char *memory_banks(void) {
    char *named = cli_environment("NAULA_MEMORY_BANKS");
    if (named != NULL) {
        char *absolute = cli_absolute_path(named);
        naula_memory_release(named);
        return absolute;
    }
#if defined(_WIN32)
    char *home = cli_environment("USERPROFILE");
#else
    char *home = cli_environment("HOME");
#endif
    char *banks = home == NULL ? NULL : cli_join(home, ".claude/projects");
    naula_memory_release(home);
    if (banks != NULL && !cli_is_folder(banks)) {
        naula_memory_release(banks);
        return NULL;
    }
    return banks;
}

/** Keeps the clone whose mending was refused first, not the way back, which is asked for with both paths exchanged. */
static naula_status mend_worktrees(void *context, const char *from, const char *to, naula_refusal *refusal) {
    const apply_context *applied = context;
    naula_status status = cli_worktrees_settle(from, to, refusal);
    if (status == NAULA_REFUSED && *applied->failed_move == NULL) {
        *applied->failed_move = naula_memory_duplicate_text(from);
        status = *applied->failed_move == NULL ? NAULA_OUT_OF_MEMORY : status;
    }
    return status;
}

static naula_status apply(sync_request *request, const naula_layout_plan *plan, naula_refusal *refusal) {
    char *banks = memory_banks();
    naula_apply_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.root = request->root;
    options.memory_banks = banks;
    options.dry_run = request->dry_run;
    options.report = report_applied;
    options.moved = mend_worktrees;
    naula_memory_release(request->put_back.failed_move);
    request->put_back.failed_move = NULL;
    apply_context context = {&request->put_back.failed_move, &request->changes, request->dry_run};
    options.context = &context;
    naula_status status = naula_layout_apply(plan, &options, refusal);
    naula_memory_release(banks);
    return status;
}

/** Whether the mending refused a move and the clone went back, with no journal left: the run can go on without it. */
static int was_put_back(const sync_request *request, naula_status status, const naula_refusal *refusal) {
    char *journal = NULL;
    naula_refusal ignored = cli_fresh_refusal();
    const char *failed = request->put_back.failed_move;
    if (status != NAULA_REFUSED || strcmp(refusal->code, SYNC_NOT_MENDED) != 0 || failed == NULL ||
        sync_put_back_reason(&request->put_back, failed) != NULL || !cli_is_folder(failed)) {
        return 0;
    }
    int is_finished = naula_journal_unfinished(request->root, &journal, &ignored) == NAULA_NOT_FOUND;
    naula_memory_release(journal);
    return is_finished;
}

/** Names the memory bank a journal nothing carries on left behind, since no later run would move it. */
static naula_status say_bank_left(const char *root) {
    journal_bank_left left;
    memset(&left, 0, sizeof left);
    char *banks = memory_banks();
    naula_status status = banks == NULL ? NAULA_NOT_FOUND : journal_find_bank_left(root, banks, &left);
    if (status == NAULA_OK) {
        if (left.is_taken) {
            cli_print_plain_lines_format(stdout, "note memory-bank-left: the clone moved from %s to %s and its memory bank "
                                         "did not: move every file of %s into %s, which is there already, joining any "
                                         "file both hold, then remove %s\n",
                                         left.from, left.to, left.bank_from, left.bank_to, left.bank_from);
        } else {
            cli_print_plain_lines_format(stdout, "note memory-bank-left: the clone moved from %s to %s and its memory bank "
                                         "did not: rename %s to %s\n",
                                         left.from, left.to, left.bank_from, left.bank_to);
        }
        journal_bank_left_release(&left);
    }
    naula_memory_release(banks);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

naula_status sync_resume_unfinished(sync_request *request, naula_refusal *refusal) {
    if (!cli_is_folder(request->root)) {
        return NAULA_OK;
    }
    char *journal = NULL;
    naula_status status = naula_journal_unfinished(request->root, &journal, refusal);
    if (status == NAULA_NOT_FOUND) {
        return NAULA_OK;
    }
    if (status == NAULA_REFUSED && strcmp(refusal->code, "journal-step-retired") == 0) {
        return say_bank_left(request->root) == NAULA_OK ? status : NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK && request->dry_run) {
        naula_refuse(refusal, "journal-unfinished", "run naula sync to finish it, then ask for a dry run",
                     "the journal %s records a run that stopped partway, and a dry run cannot say what finishing it "
                     "changes",
                     journal);
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK) {
        size_t changes = request->changes;
        cli_print_plain_lines_format(stdout, "resume %s\n", journal);
        char *banks = memory_banks();
        naula_apply_options options;
        memset(&options, 0, sizeof options);
        options.size = sizeof options;
        options.root = request->root;
        options.memory_banks = banks;
        options.report = report_applied;
        options.moved = mend_worktrees;
        apply_context context = {&request->put_back.failed_move, &request->changes, 0};
        options.context = &context;
        status = naula_journal_resume(journal, &options, refusal);
        if (was_put_back(request, status, refusal)) {
            status = sync_put_back_keep(&request->put_back, refusal);
        }
        request->finished_changes += request->changes - changes;
        naula_memory_release(banks);
    }
    naula_memory_release(journal);
    return status;
}

static void forget_link(sync_model *model, const char *path) {
    for (size_t index = 0; index < model->links.count; index++) {
        naula_layout_link *link = &model->links.links[index];
        if (layout_path_equal(link->path, path)) {
            naula_memory_release(link->path);
            naula_memory_release(link->target);
            memmove(link, link + 1, (model->links.count - index - 1) * sizeof *link);
            model->links.count--;
            return;
        }
    }
}

/**
 * Removes the link naula made at `checkout` or above it before the clone needs the folder there, as the plan would once
 * every repo is cloned. It is a plan of its own with its own journal, so a run killed here resumes as any other; only a
 * step the plan holds is taken, so a link naula has no record of is never one.
 */
static naula_status clear_the_way(sync_request *request, sync_model *model, naula_layout_plan *plan,
                                  const char *checkout, naula_refusal *refusal) {
    for (size_t index = 0; index < plan->step_count; index++) {
        naula_layout_step *step = &plan->steps[index];
        if (step->kind != NAULA_REMOVE_LINK || !layout_path_encloses(step->path, checkout)) {
            continue;
        }
        naula_layout_plan removal = {sizeof removal, step, 1};
        naula_status status = apply(request, &removal, refusal);
        if (status == NAULA_OK) {
            forget_link(model, step->path);
            sync_drop_step(plan, index);
        }
        return status;
    }
    return NAULA_OK;
}

/** Where each repo the run clones goes, in the order of the model, NULL for one it does not clone. */
static naula_status find_missing(const sync_request *request, sync_model *model, const naula_layout_plan *plan,
                                 char **checkouts, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        const naula_layout_repo *repo = &model->repos[index].layout;
        if (repo->current_path != NULL || repo->id.kind != NAULA_ID_GIT || repo->left_code != NULL) {
            continue;
        }
        status = planned_checkout_of(request, model, plan, index, &checkouts[index], refusal);
        if (checkouts[index] != NULL && !may_clone_at(request, model->orgs[0].declaration, checkouts[index])) {
            naula_memory_release(checkouts[index]);
            checkouts[index] = NULL;
        }
    }
    return status;
}

static naula_status clone_into(sync_request *request, sync_model *model, naula_layout_plan *plan, sync_repo *repo,
                               const char *checkout, naula_refusal *refusal) {
    int naula_remote = 0;
    naula_status status = check_clone(request->root, repo, checkout, &naula_remote, refusal);
    if (status == NAULA_OK) {
        status = clear_the_way(request, model, plan, checkout, refusal);
    }
    if (status == NAULA_OK && !request->dry_run) {
        status = clone_one(request->root, repo, checkout, refusal);
        count_change_for_test(status);
    }
    if (status == NAULA_OK && request->dry_run) {
        cli_print_plain_lines_format(stdout, "would clone %s %s\n", repo->layout.name, checkout);
    }
    request->changes += status == NAULA_OK;
    return status;
}

static void release_checkouts(char **checkouts, size_t count) {
    for (size_t index = 0; checkouts != NULL && index < count; index++) {
        naula_memory_release(checkouts[index]);
    }
    naula_memory_release(checkouts);
}

/** find_missing into a list of its own. Release with release_checkouts, whatever it answers. */
static naula_status list_missing(const sync_request *request, sync_model *model, const naula_layout_plan *plan,
                                 char ***checkouts, naula_refusal *refusal) {
    size_t length = (model->repo_count + 1) * sizeof **checkouts;
    *checkouts = naula_memory_allocate(length);
    if (*checkouts == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(*checkouts, 0, length);
    return find_missing(request, model, plan, *checkouts, refusal);
}

static naula_status add_line(cli_paths *lines, char *line) {
    naula_status status = line == NULL ? NAULA_OUT_OF_MEMORY : cli_paths_add(lines, line);
    naula_memory_release(line);
    return status;
}

typedef struct step_list {
    cli_paths *lines;
    naula_status status;
} step_list;

static void list_step(void *context, const naula_layout_step *step, naula_status status) {
    step_list *list = context;
    if (status == NAULA_OK && list->status == NAULA_OK) {
        list->status = add_line(list->lines, sync_step_text(step));
    }
}

/** The steps of the plan that the disk does not hold yet, which are the ones a run says. */
static naula_status list_steps(const char *root, const naula_layout_plan *plan, cli_paths *lines,
                               naula_refusal *refusal) {
    step_list list = {lines, NAULA_OK};
    naula_apply_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.root = root;
    options.dry_run = 1;
    options.report = list_step;
    options.context = &list;
    naula_status status = naula_layout_apply(plan, &options, refusal);
    return status == NAULA_OK ? list.status : status;
}

static naula_status list_clones(const sync_request *request, sync_model *model, const naula_layout_plan *plan,
                                cli_paths *lines, naula_refusal *refusal) {
    char **checkouts = NULL;
    naula_status status = list_missing(request, model, plan, &checkouts, refusal);
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        if (checkouts[index] != NULL) {
            status = add_line(lines, cli_format("clone %s %s", model->repos[index].layout.name, checkouts[index]));
        }
    }
    release_checkouts(checkouts, model->repo_count);
    return status;
}

/** What the run is about to do to the disk, a line each: the root's file, the clones and the steps of the plan. */
static naula_status list_layout(const sync_request *request, sync_model *model, const naula_layout_plan *plan,
                                cli_paths *lines, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    if (request->write_root_file) {
        status = add_line(lines, cli_format("file %s/.naula.json", request->root));
    }
    if (status == NAULA_OK && !request->founds_only) {
        status = list_clones(request, model, plan, lines, refusal);
    }
    return status == NAULA_OK && !request->founds_only ? list_steps(request->root, plan, lines, refusal) : status;
}

typedef naula_status (*shown_comparison)(const cli_paths *shown, const cli_paths *now, naula_refusal *refusal);

/** Holds the run to what a preview has shown. Without one the listing still refuses what no step may replace. */
static naula_status hold_to_what_was_shown(const sync_request *request, sync_model *model, const naula_layout_plan *plan,
                                           shown_comparison compare, naula_refusal *refusal) {
    cli_paths now = {NULL, 0};
    naula_status status = list_layout(request, model, plan, &now, refusal);
    if (status == NAULA_OK && request->is_previewed) {
        status = compare(&request->shown_layout, &now, refusal);
    }
    cli_paths_release(&now);
    return status;
}

/** Before anything of the root changes: a preview keeps what it is about to show, the run after it is held to that. */
static naula_status settle_what_is_shown(sync_request *request, sync_model *model, const naula_layout_plan *plan,
                                         naula_refusal *refusal) {
    if (request->is_preview) {
        return list_layout(request, model, plan, &request->shown_layout, refusal);
    }
    return request->dry_run ? NAULA_OK : hold_to_what_was_shown(request, model, plan, sync_shown_compare, refusal);
}

/**
 * Clones every placed repo that has no checkout yet straight into the checkout the plan gives it, so the plan made
 * afterwards moves nothing. The plan already refused every link at or above those folders but one it removes itself.
 */
static naula_status clone_missing(sync_request *request, sync_model *model, naula_layout_plan *plan,
                                  int *cloned, naula_refusal *refusal) {
    char **checkouts = NULL;
    naula_status status = list_missing(request, model, plan, &checkouts, refusal);
    if (status == NAULA_OK) {
        status = sync_say_clones(model, checkouts, request->dry_run);
    }
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        if (checkouts[index] == NULL) {
            continue;
        }
        status = clone_into(request, model, plan, &model->repos[index], checkouts[index], refusal);
        if (status == NAULA_OK) {
            model->repos[index].layout.current_path = checkouts[index];
            checkouts[index] = NULL;
            *cloned = 1;
        }
    }
    release_checkouts(checkouts, model->repo_count);
    return status;
}

/**
 * A relink runs inside git, whose process works in the checkout, so it moves none: a plan that moves one is refused
 * whole, left for naula sync.
 */
static naula_status refuse_moves(const naula_layout_plan *plan, naula_refusal *refusal) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_MOVE_CHECKOUT) {
            naula_refuse(refusal, "relink-needs-move", "run naula sync, which moves it while no git works inside it",
                         "the layout moves %s to %s, which a relink inside git never does", step->path, step->target);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

/** One plan over the model as it stands, every link that has to stay kept. */
static naula_status plan_once(cli_context *context, const sync_request *request, sync_model *model,
                              naula_layout_plan *plan, naula_refusal *refusal) {
    naula_layout_input input;
    memset(plan, 0, sizeof *plan);
    plan->size = sizeof *plan;
    naula_status status = sync_input(request, model, &input);
    if (status == NAULA_OK) {
        status = naula_layout_plan_make(&input, plan, refusal);
    }
    size_t kept = 1;
    while (status == NAULA_OK && kept > 0) {
        status = sync_keep_hidden_links(context, request, model, plan, &kept);
        if (status != NAULA_OK || kept > 0) {
            naula_layout_plan_release(plan);
        }
        if (status == NAULA_OK && kept > 0) {
            status = naula_layout_plan_make(&input, plan, refusal);
        }
    }
    return status;
}

static naula_status make_plan(cli_context *context, const sync_request *request, sync_model *model,
                              naula_layout_plan *plan, naula_refusal *refusal) {
    size_t left = 1;
    naula_status status = NAULA_OK;
    while (status == NAULA_OK && left > 0) {
        status = plan_once(context, request, model, plan, refusal);
        if (status == NAULA_OK) {
            status = sync_leave_unmovable(model, &request->put_back, plan, &left);
        }
        if (status != NAULA_OK || left > 0) {
            naula_layout_plan_release(plan);
        }
    }
    if (status == NAULA_OK) {
        status = sync_weigh_the_disk(request->root, plan, refusal);
    }
    if (status == NAULA_OK) {
        status = sync_plan_left_org_folders(request, plan);
    }
    if (status != NAULA_OK) {
        naula_layout_plan_release(plan);
    }
    return status;
}

/** A repo `naula clone` names is kept in the top org unless an account the root already holds has it. */
static naula_status keep_cloned(cli_context *context, sync_request *request, sync_model *model,
                                naula_refusal *refusal) {
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_status status = naula_id_parse(request->clone->id, strlen(request->clone->id), &id, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int held = sync_model_holds(model, &id);
    naula_id_release(&id);
    if (held) {
        return NAULA_OK;
    }
    status = sync_gather_extra(context, model, request->clone, refusal);
    if (status == NAULA_OK) {
        status = sync_root_add_extra(&request->root_file, request->clone);
        request->write_root_file = request->write_root_file || status == NAULA_OK;
    }
    return status;
}

static int declares_name(const naula_org_declaration *declaration, const char *name) {
    if (declaration->name != NULL && same_name(declaration->name, name)) {
        return 1;
    }
    for (size_t index = 0; index < declaration->suborg_count; index++) {
        if (declares_name(&declaration->suborgs[index], name)) {
            return 1;
        }
    }
    return 0;
}

static int holds_org_named(const sync_model *model, const char *name) {
    for (size_t index = 0; index < model->org_count; index++) {
        if (declares_name(model->orgs[index].declaration, name)) {
            return 1;
        }
    }
    return 0;
}

/** Plans what is left from what stands by now, the clone just put back left as it is. */
static naula_status plan_the_rest(cli_context *context, sync_request *request, sync_model *model,
                                  naula_layout_plan *plan, naula_refusal *refusal) {
    naula_status status = sync_follow_done(request->root, model, &request->put_back, plan, refusal);
    naula_layout_plan next;
    if (status == NAULA_OK) {
        status = make_plan(context, request, model, &next, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    print_reports(&next, plan);
    naula_layout_plan_release(plan);
    *plan = next;
    return sync_put_links_back(&request->put_back, plan);
}

/** Applies the plan, and goes on with the rest where a clone was put back since a worktree of it fails in the new place. */
static naula_status apply_what_works(cli_context *context, sync_request *request, sync_model *model,
                                     naula_layout_plan *plan, naula_refusal *refusal) {
    for (;;) {
        naula_status status = request->dry_run ? NAULA_OK : sync_correct_records(model, refusal);
        if (status == NAULA_OK) {
            status = apply(request, plan, refusal);
        }
        if (!was_put_back(request, status, refusal)) {
            return status == NAULA_OK ? sync_join_moves(&request->put_back, plan) : status;
        }
        status = sync_put_back_keep(&request->put_back, refusal);
        if (status == NAULA_OK) {
            status = plan_the_rest(context, request, model, plan, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
}

/** Makes the root's folder and takes its lock where that was not there to be held yet, then writes its file. */
static naula_status write_root(sync_request *request, int *held, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    if (request->dry_run) {
        if (request->write_root_file) {
            cli_print_plain_lines_format(stdout, "would file %s/.naula.json\n", request->root);
            request->changes++;
        }
        return NAULA_OK;
    }
    if (!*held) {
        status = cli_make_folders(request->root, refusal);
        if (status == NAULA_OK) {
            status = naula_root_hold(request->root, refusal);
        }
        *held = status == NAULA_OK;
    }
    if (status == NAULA_OK && request->write_root_file) {
        status = naula_root_file_write(request->root, &request->root_file, refusal);
        request->changes += status == NAULA_OK;
        count_change_for_test(status);
    }
    return status;
}

static size_t count_left_out(const naula_layout_plan *plan) {
    size_t count = 0;
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        count += step->kind == NAULA_REPORT && strcmp(step->code, "category-invalid") == 0;
    }
    return count;
}

/** What the run leaves alone and proposes, unless the preview before it said so already. */
static naula_status say_what_stays(const sync_request *request, const sync_model *model, const naula_layout_plan *plan) {
    print_reports(plan, request->is_previewed ? &request->previewed : NULL);
    return request->is_previewed ? NAULA_OK : propose_members(model);
}

static naula_status gather_repos(cli_context *context, sync_request *request, sync_model *model,
                                 naula_refusal *refusal) {
    naula_status status = sync_gather(context, request, model, refusal);
    if (status == NAULA_OK && request->org_filter != NULL && !holds_org_named(model, request->org_filter)) {
        naula_refuse(refusal, "org-not-held", "name an org this root holds, or hold it first",
                     "this root holds no org named %s", request->org_filter);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && request->clone != NULL) {
        status = keep_cloned(context, request, model, refusal);
    }
    return status;
}

/** Gathers the repos and plans; `plan` is empty where that was refused. */
static naula_status plan_the_layout(cli_context *context, sync_request *request, sync_model *model,
                                    naula_layout_plan *plan, naula_refusal *refusal) {
    memset(plan, 0, sizeof *plan);
    naula_status status = gather_repos(context, request, model, refusal);
    if (status == NAULA_OK) {
        status = sync_place_by_rules(context, request, model, refusal);
    }
    return status == NAULA_OK ? make_plan(context, request, model, plan, refusal) : status;
}

static naula_status carry_out(cli_context *context, sync_request *request, sync_model *model, naula_layout_plan *plan,
                              naula_refusal *refusal) {
    int cloned = 0;
    naula_status status = clone_missing(request, model, plan, &cloned, refusal);
    if (status == NAULA_OK && cloned) {
        naula_layout_plan_release(plan);
        status = make_plan(context, request, model, plan, refusal);
        if (status == NAULA_OK) {
            status = hold_to_what_was_shown(request, model, plan, sync_shown_refuse_new, refusal);
        }
    }
    if (status == NAULA_OK && request->relink_only) {
        status = refuse_moves(plan, refusal);
    }
    if (status == NAULA_OK) {
        status = say_what_stays(request, model, plan);
    }
    if (status == NAULA_OK) {
        status = apply_what_works(context, request, model, plan, refusal);
    }
    if (status == NAULA_OK) {
        status = collect_rules_files(request, plan);
        request->left_out = count_left_out(plan);
    }
    if (status == NAULA_OK && !request->dry_run) {
        sync_say_kept_org_folders(plan);
    }
    return status;
}

static naula_status lay_out(cli_context *context, sync_request *request, sync_model *model, int *held,
                            naula_refusal *refusal) {
    if (request->look != NULL) {
        naula_status status = gather_repos(context, request, model, refusal);
        return status == NAULA_OK ? request->look(context, request, model, refusal) : status;
    }
    naula_layout_plan plan;
    naula_status status = plan_the_layout(context, request, model, &plan, refusal);
    if (status == NAULA_OK && request->plan_only) {
        status = collect_rules_files(request, &plan);
    } else if (status == NAULA_OK) {
        if (!request->relink_only && !request->is_previewed) {
            sync_say_passed_over(model);
        }
        status = settle_what_is_shown(request, model, &plan, refusal);
        if (status == NAULA_OK) {
            status = write_root(request, held, refusal);
        }
        if (status == NAULA_OK && !request->founds_only) {
            status = carry_out(context, request, model, &plan, refusal);
        }
        if (status == NAULA_OK && request->is_preview) {
            request->is_previewed = 1;
            request->previewed = plan;
            return NAULA_OK;
        }
    }
    naula_layout_plan_release(&plan);
    return status;
}

#if defined(NAULA_TEST_HOOKS)
/** Moves a home's branch once the gate has judged, so a test sees whether the run works from a tip it never judged. */
static void move_a_home_after_the_gate(cli_context *context) {
    char *repository = cli_environment("NAULA_TEST_AFTER_GATE_REPO");
    char *commit = cli_environment("NAULA_TEST_AFTER_GATE_COMMIT");
    if (repository != NULL && commit != NULL) {
        const char *arguments[] = {"update-ref", "HEAD", commit, NULL};
        naula_run_result result;
        naula_refusal ignored = cli_fresh_refusal();
        if (cli_git(repository, arguments, &result, &ignored) == NAULA_OK) {
            naula_run_result_release(&result);
        }
        cli_history_forget_fetches(context->history);
    }
    naula_memory_release(commit);
    naula_memory_release(repository);
}
#endif

naula_status sync_run(cli_context *context, sync_request *request, naula_refusal *refusal) {
    int held = request->root_held;
    size_t host_changes = context->host_changes;
    naula_status status = NAULA_OK;
    request->changes = 0;
    context->shown_writes = request->is_preview || request->is_previewed ? &request->shown_writes : NULL;
    if (!held && !request->dry_run && cli_is_folder(request->root)) {
        status = naula_root_hold(request->root, refusal);
        held = status == NAULA_OK;
    }
    if (status == NAULA_OK && !request->plan_only && !request->relink_only) {
        status = sync_resume_unfinished(request, refusal);
    }
    int incomplete = 0;
    sync_gate *gate = NULL;
    request->carries_org_changes = request->reconcile && !request->relink_only;
    if (status == NAULA_OK) {
        FILE *say = request->relink_only || request->look != NULL ? stderr : stdout;
        status = sync_gate_open(context, request, say, &gate, refusal);
        request->gate = gate;
    }
#if defined(NAULA_TEST_HOOKS)
    move_a_home_after_the_gate(context);
#endif
    int moves_ran = request->carries_org_changes;
    if (status == NAULA_OK && moves_ran) {
        status = sync_org_moves(context, request, stdout, &incomplete, refusal);
    }
    if (status == NAULA_OK && moves_ran) {
        status = sync_gate_accept_suborg_accounts(gate, context);
    }
    const char *named = request->org_filter;
    const char *renamed = status == NAULA_OK ? sync_gate_renamed(gate, named) : NULL;
    if (renamed != NULL) {
        cli_print_plain_lines_format(stdout, "org %s is now named %s; this run works on it by the new name\n",
                                     request->org_filter, renamed);
        request->org_filter = renamed;
    }
    if (status == NAULA_OK && request->reconcile) {
        int pushed_incomplete = 0;
        status = sync_push_half(context, request, &pushed_incomplete, refusal);
        incomplete = incomplete || pushed_incomplete;
    }
    sync_model model;
    memset(&model, 0, sizeof model);
    if (status == NAULA_OK) {
        status = lay_out(context, request, &model, &held, refusal);
    }
    request->changes += context->host_changes - host_changes;
    if (status == NAULA_OK && model.held_id_count > 0 && !request->founds_only && request->look == NULL) {
        if (refusal != NULL) {
            *refusal = model.first_held;
        }
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && incomplete) {
        naula_refuse(refusal, "reconcile-incomplete", "run naula sync again once the hosts answer",
                     "the root is laid out, and the hosts of at least one repo do not match its repo.json yet");
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && gate != NULL && !request->dry_run) {
        status = sync_gate_record(gate, request, moves_ran, refusal);
    }
    if (status != NAULA_OK || request->put_back.paths.count > 0) {
        cli_print_questions(context);
    }
    sync_model_release(&model);
    request->gate = NULL;
    context->shown_writes = NULL;
    request->org_filter = named;
    sync_gate_release(gate);
    if (held && !request->root_held) {
        naula_root_unhold();
    }
    return status;
}
