#include "commit_checks.h"

#include <string.h>

#include "naula/git.h"
#include "naula/memory.h"
#include "workflow_reader.h"
#include "workflow_triggers.h"

#define JOB_SEPARATOR " / "
#define FOLDER_LIMIT 3

/** The heavier of two verdicts stands, the first among equals. */
typedef struct verdict_weights {
    int of[COMMIT_WITHOUT_CI];
} verdict_weights;

/** Of one workflow's push runs a green one counts, then one that may still turn green, then one a machine never took. */
static const verdict_weights best_of_runs = {{[COMMIT_PASSED] = 4, [COMMIT_RUNNING] = 3, [COMMIT_UNCLAIMED] = 2,
                                              [COMMIT_FAILED] = 1}};
/** Of one run's jobs the worst counts, and a skipped one is fine beside a green one. */
static const verdict_weights worst_of_jobs = {{[COMMIT_FAILED] = 4, [COMMIT_UNCLAIMED] = 3, [COMMIT_RUNNING] = 2,
                                               [COMMIT_PASSED] = 1}};
static const verdict_weights worst_of_workflows = {{[COMMIT_FAILED] = 4, [COMMIT_UNCLAIMED] = 3, [COMMIT_RUNNING] = 2,
                                                    [COMMIT_UNTESTED] = 1}};

int commit_verdict_outweighs(commit_verdict said, commit_verdict standing) {
    static const int gravity[] = {[COMMIT_UNREAD] = 6,   [COMMIT_FAILED] = 5,     [COMMIT_UNCLAIMED] = 4, [COMMIT_RUNNING] = 3,
                                  [COMMIT_UNTESTED] = 2, [COMMIT_WITHOUT_CI] = 1, [COMMIT_PASSED] = 0};
    return standing != COMMIT_PASSED && (said == COMMIT_PASSED || gravity[said] > gravity[standing]);
}

typedef struct judgement {
    commit_verdict verdict;
    const naula_check *decisive;
    int is_made;
} judgement;

static void weigh(judgement *standing, const verdict_weights *weights, commit_verdict verdict, const naula_check *check) {
    if (!standing->is_made || weights->of[verdict] > weights->of[standing->verdict]) {
        standing->verdict = verdict;
        standing->decisive = check;
        standing->is_made = 1;
    }
}

static commit_verdict verdict_of(const naula_check *check) {
    switch (check->state) {
        case NAULA_CHECK_PASSED:
            return COMMIT_PASSED;
        case NAULA_CHECK_RUNNING:
            return COMMIT_RUNNING;
        case NAULA_CHECK_UNCLAIMED:
            return COMMIT_UNCLAIMED;
        case NAULA_CHECK_SKIPPED:
            return COMMIT_UNTESTED;
        default:
            return COMMIT_FAILED;
    }
}

/** Whether a push ran the workflow: a run of another event may skip the jobs a push tests, so its green proves nothing. */
static int is_run_of(const naula_check *check, const char *path) {
    return check->number != 0 && check->is_push && strcmp(check->workflow, path) == 0;
}

static int is_job_of(const naula_check *check, const char *name) {
    size_t length = strlen(name);
    return check->number == 0 && check->is_push && strncmp(check->workflow, name, length) == 0 &&
           strncmp(check->workflow + length, JOB_SEPARATOR, strlen(JOB_SEPARATOR)) == 0;
}

typedef int (*belongs_to)(const naula_check *check, const char *workflow);

static judgement judge_workflow(const char *workflow, belongs_to belongs, const verdict_weights *weights,
                                const naula_check *checks, size_t count) {
    judgement standing = {COMMIT_UNTESTED, NULL, 0};
    for (size_t index = 0; index < count; index++) {
        if (belongs(&checks[index], workflow)) {
            weigh(&standing, weights, verdict_of(&checks[index]), &checks[index]);
        }
    }
    return standing;
}

static judgement judge_one(const commit_workflows *workflows, const char *name, const naula_check *checks, size_t count) {
    return workflows->are_named ? judge_workflow(name, is_job_of, &worst_of_jobs, checks, count)
                                : judge_workflow(name, is_run_of, &best_of_runs, checks, count);
}

/** Weighs each workflow of the list; without a run one is untested where `must_run`, else passed over. */
static void judge_listed(const commit_workflows *workflows, char *const *names, size_t name_count, int must_run,
                         const naula_check *checks, size_t count, judgement *commit) {
    for (size_t index = 0; index < name_count; index++) {
        judgement found = judge_one(workflows, names[index], checks, count);
        if (found.is_made || must_run) {
            weigh(commit, &worst_of_workflows, found.verdict, found.decisive);
        }
    }
}

static int is_in(char *const *names, size_t name_count, belongs_to belongs, const naula_check *check) {
    for (size_t index = 0; index < name_count; index++) {
        if (belongs(check, names[index])) {
            return 1;
        }
    }
    return 0;
}

static int is_judged_already(const commit_workflows *workflows, const naula_check *check) {
    belongs_to belongs = workflows->are_named ? is_job_of : is_run_of;
    return is_in(workflows->starting, workflows->starting_count, belongs, check) ||
           is_in(workflows->unreadable, workflows->unreadable_count, belongs, check) ||
           is_in(workflows->others, workflows->others_count, belongs, check);
}

static int ends_in(const char *text, const char *ending) {
    size_t length = strlen(text);
    size_t ending_length = strlen(ending);
    return length >= ending_length && strcmp(text + length - ending_length, ending) == 0;
}

/**
 * Whether a check with no number is a workflow's job that no push started. Gitea and Forgejo end a context in the event;
 * a reporter of its own names none there, and may say something of the commit.
 */
static int is_job_of_another_event(const naula_check *check) {
    static const char *const events[] = {" (merge_group)",         " (pull_request)",
                                         " (pull_request_review)", " (pull_request_review_comment)",
                                         " (pull_request_target)", " (release)",
                                         " (schedule)",            " (workflow_dispatch)"};
    if (check->is_push || strstr(check->workflow, JOB_SEPARATOR) == NULL) {
        return 0;
    }
    for (size_t index = 0; index < sizeof events / sizeof events[0]; index++) {
        if (ends_in(check->workflow, events[index])) {
            return 1;
        }
    }
    return 0;
}

/**
 * Whether the check is another reporter's that has nothing to say of the commit, neutral or skipped. A push's job of a
 * workflow naula could not name is none: skipped, it may be all that workflow did.
 */
static int is_silent_reporter(const commit_workflows *workflows, const naula_check *check) {
    int is_push_job = workflows->are_named && check->is_push;
    return check->number == 0 && check->state == NAULA_CHECK_SKIPPED && !is_push_job && !is_job_of_another_event(check);
}

/**
 * Whether more than one file may have posted this push's job, so that a green one may have replaced another's red.
 *
 * @implNote Gitea and Forgejo answer the newest status of a context alone. At Gitea 1.22 a workflow without a `name` posts
 * ` / <job>`, which the host trims, so all such files share the empty name.
 */
static int is_shared_job(const commit_workflows *workflows, const naula_check *check) {
    if (!workflows->are_named || check->number != 0 || !check->is_push) {
        return 0;
    }
    int has_empty_name = strncmp(check->workflow, "/ ", 2) == 0;
    size_t candidates = workflows->unread_name_count + (has_empty_name ? workflows->nameless_count : 0);
    return candidates > 1 || is_in(workflows->shared, workflows->shared_count, is_job_of, check);
}

static void judge_unlisted(const commit_workflows *workflows, const naula_check *check, const naula_check *checks,
                           size_t count, judgement *commit) {
    if (check->number != 0 && check->is_push) {
        judgement found = judge_workflow(check->workflow, is_run_of, &best_of_runs, checks, count);
        weigh(commit, &worst_of_workflows, found.verdict, found.decisive);
    } else if (check->number == 0 && !is_job_of_another_event(check)) {
        commit_verdict verdict = verdict_of(check);
        int proves_nothing = verdict == COMMIT_PASSED && is_shared_job(workflows, check);
        weigh(commit, &worst_of_workflows, proves_nothing ? COMMIT_UNTESTED : verdict, check);
    }
}

static int has_no_workflow(const commit_workflows *workflows) {
    return workflows->starting_count + workflows->unreadable_count + workflows->may_start_count +
               workflows->untold_count ==
           0;
}

commit_verdict commit_judge(const commit_workflows *workflows, const naula_check *checks, size_t count,
                            const naula_check **decisive) {
    judgement commit = {COMMIT_UNTESTED, NULL, 0};
    judge_listed(workflows, workflows->starting, workflows->starting_count, 1, checks, count, &commit);
    judge_listed(workflows, workflows->unreadable, workflows->unreadable_count, 1, checks, count, &commit);
    judge_listed(workflows, workflows->others, workflows->others_count, 0, checks, count, &commit);
    if (workflows->untold_count > 0) {
        weigh(&commit, &worst_of_workflows, COMMIT_UNTESTED, NULL);
    }
    for (size_t index = 0; index < count; index++) {
        if (!is_silent_reporter(workflows, &checks[index]) && !is_judged_already(workflows, &checks[index])) {
            judge_unlisted(workflows, &checks[index], checks, count, &commit);
        }
    }
    *decisive = commit.decisive;
    int is_without_ci = !commit.is_made && has_no_workflow(workflows);
    return is_without_ci ? COMMIT_WITHOUT_CI : commit.verdict;
}

/**
 * One file of the workflow folder. `name` is what its checks are called by, NULL where that could not be read, and
 * `is_nameless` says that it is the file's own, as the workflow states none.
 */
typedef struct workflow_file {
    char *path;
    char *name;
    int is_nameless;
    workflow_start start;
} workflow_file;

/** `is_no_folder`: something other than a folder sits where the folder would. */
typedef struct workflow_folder {
    workflow_file *files;
    size_t count;
    int exists;
    int is_no_folder;
} workflow_folder;

/**
 * Where a host looks for workflow files: the first of `folders` that exists. `is_gitea`: the folders below it count too,
 * and the host's checks name the workflow and not its file.
 */
typedef struct workflow_places {
    const char *provider;
    const char *folders[FOLDER_LIMIT];
    int is_gitea;
} workflow_places;

/** @implNote Read in go-gitea/gitea at v1.22.0 and on forgejo's main branch, `ListWorkflows`, on 2026-12-17. */
static const workflow_places named_places[] = {
    {"gitea", {".gitea/workflows", ".github/workflows", NULL}, 1},
    {"forgejo", {".forgejo/workflows", ".gitea/workflows", ".github/workflows"}, 1}};
static const workflow_places other_places = {NULL, {".github/workflows", NULL, NULL}, 0};

static const workflow_places *places_of(const char *provider) {
    for (size_t index = 0; index < sizeof named_places / sizeof named_places[0]; index++) {
        if (strcmp(named_places[index].provider, provider) == 0) {
            return &named_places[index];
        }
    }
    return &other_places;
}

static void release_folder(workflow_folder *folder) {
    for (size_t index = 0; index < folder->count; index++) {
        naula_memory_release(folder->files[index].path);
        naula_memory_release(folder->files[index].name);
    }
    naula_memory_release(folder->files);
    memset(folder, 0, sizeof *folder);
}

static naula_status ask_git(const char *repository, const char *const *arguments, naula_run_result *result,
                            naula_refusal *refusal) {
    naula_status status = naula_git_run(repository, arguments, NULL, 0, result, refusal);
    if (status == NAULA_OK && result->exit_code != 0) {
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

static const char *base_of(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

/** The name a host that names no file gives the workflow: the one it states, else its file's. */
static naula_status name_by_content(const uint8_t *bytes, size_t length, workflow_file *file) {
    workflow_word stated = {NULL, 0};
    workflow_name_answer answer = workflow_read_name(bytes, length, &stated);
    if (answer == WORKFLOW_NAME_UNREADABLE) {
        return NAULA_OK;
    }
    file->is_nameless = answer == WORKFLOW_NAME_ABSENT;
    file->name = answer == WORKFLOW_NAME_STATED ? cli_format("%.*s", (int)stated.length, stated.text)
                                                : naula_memory_duplicate_text(base_of(file->path));
    return file->name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status read_workflow(const char *repository, const char *blob, const char *branch, int is_gitea,
                                  workflow_file *file, naula_refusal *refusal) {
    const char *arguments[] = {"cat-file", "blob", blob, NULL};
    naula_run_result result;
    naula_status status = ask_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const uint8_t *bytes = (const uint8_t *)result.output;
    file->start = workflow_starts_on_push(bytes, result.output_length, branch);
    if (is_gitea) {
        status = name_by_content(bytes, result.output_length, file);
    } else {
        file->name = naula_memory_duplicate_text(file->path);
        status = file->name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status add_file(workflow_folder *folder, const char *path, workflow_file **added) {
    workflow_file *grown = naula_memory_reallocate(folder->files, (folder->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    folder->files = grown;
    *added = &grown[folder->count];
    memset(*added, 0, sizeof **added);
    (*added)->path = naula_memory_duplicate_text(path);
    if ((*added)->path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    folder->count++;
    return NAULA_OK;
}

static int is_workflow_path(const char *path, const char *folder, int is_gitea) {
    const char *below = path + strlen(folder) + 1;
    return (is_gitea || strchr(below, '/') == NULL) && (ends_in(path, ".yml") || ends_in(path, ".yaml"));
}

/** Takes one entry `<mode> <type> <id>\t<path>` of `git ls-tree`. */
static naula_status take_entry(const char *repository, char *entry, const char *folder_path, int is_gitea,
                               const char *branch, workflow_folder *folder, naula_refusal *refusal) {
    char *path = strchr(entry, '\t');
    char *type = strchr(entry, ' ');
    char *blob = type == NULL ? NULL : strchr(type + 1, ' ');
    if (path == NULL || blob == NULL || blob > path) {
        naula_refuse(refusal, "git-failed", "run `git ls-tree` there by hand",
                     "git listed the tree of %s in a form naula cannot read", repository);
        return NAULA_REFUSED;
    }
    *path++ = '\0';
    *blob++ = '\0';
    if (strcmp(path, folder_path) == 0) {
        folder->is_no_folder = 1;
        return NAULA_OK;
    }
    if (strcmp(type + 1, "blob") != 0 || !is_workflow_path(path, folder_path, is_gitea)) {
        return NAULA_OK;
    }
    workflow_file *file = NULL;
    naula_status status = add_file(folder, path, &file);
    return status == NAULA_OK ? read_workflow(repository, blob, branch, is_gitea, file, refusal) : status;
}

/** @implNote Git lists nothing for a path no tree holds and fails on a tree it cannot read, so the two stay apart. */
static naula_status read_folder(const char *repository, const char *commit, const char *path, int is_gitea,
                                const char *branch, workflow_folder *folder, naula_refusal *refusal) {
    const char *arguments[] = {"ls-tree", "-r", "-z", "--full-tree", commit, "--", path, NULL};
    naula_run_result result;
    naula_status status = ask_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    folder->exists = result.output_length > 0;
    char *end = result.output + result.output_length;
    for (char *entry = result.output; status == NAULA_OK && entry < end;) {
        char *next = entry + strlen(entry) + 1;
        status = take_entry(repository, entry, path, is_gitea, branch, folder, refusal);
        entry = next;
    }
    naula_run_result_release(&result);
    return status;
}

static int continues(const char *longer, const char *name) {
    size_t length = strlen(name);
    return strncmp(longer, name, length) == 0 &&
           (longer[length] == '\0' || strncmp(longer + length, JOB_SEPARATOR, strlen(JOB_SEPARATOR)) == 0);
}

/**
 * Whether a check of the file could as well be another file's: `a / b / job` is of `a` and of `a / b`, and a name that
 * could not be read may be any.
 */
static int shares_its_checks(const workflow_folder *folder, size_t which) {
    const char *name = folder->files[which].name;
    for (size_t index = 0; index < folder->count; index++) {
        const char *other = folder->files[index].name;
        if (index != which && (other == NULL || continues(name, other) || continues(other, name))) {
            return 1;
        }
    }
    return 0;
}

static naula_status add_name(char ***names, size_t *count, const char *name) {
    char **grown = naula_memory_reallocate(*names, (*count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *names = grown;
    grown[*count] = naula_memory_duplicate_text(name);
    if (grown[*count] == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    (*count)++;
    return NAULA_OK;
}

/** Keeps what the jobs of a file this push need not start are called by; a host that names the file needs none of it. */
static naula_status sort_other(const workflow_file *file, int is_told, commit_workflows *workflows) {
    if (!workflows->are_named) {
        return NAULA_OK;
    }
    workflows->nameless_count += file->is_nameless;
    if (file->name == NULL) {
        workflows->unread_name_count++;
        return NAULA_OK;
    }
    return is_told ? add_name(&workflows->others, &workflows->others_count, file->name)
                   : add_name(&workflows->shared, &workflows->shared_count, file->name);
}

static naula_status sort_file(const workflow_folder *folder, size_t which, commit_workflows *workflows) {
    const workflow_file *file = &folder->files[which];
    int is_told = file->name != NULL && !(workflows->are_named && shares_its_checks(folder, which));
    workflows->may_start_count += file->start == WORKFLOW_MAY_START;
    if (file->start == WORKFLOW_STARTS_NOT || file->start == WORKFLOW_MAY_START) {
        return sort_other(file, is_told, workflows);
    }
    if (!is_told) {
        workflows->untold_count++;
        return NAULA_OK;
    }
    return file->start == WORKFLOW_STARTS
               ? add_name(&workflows->starting, &workflows->starting_count, file->name)
               : add_name(&workflows->unreadable, &workflows->unreadable_count, file->name);
}

naula_status commit_workflows_in(const char *repository, const char *provider, const char *commit, const char *branch,
                                 commit_workflows *workflows, naula_refusal *refusal) {
    const workflow_places *places = places_of(provider);
    workflow_folder folder = {0};
    naula_status status = NAULA_OK;
    memset(workflows, 0, sizeof *workflows);
    workflows->are_named = places->is_gitea;
    for (size_t index = 0;
         status == NAULA_OK && !folder.exists && index < FOLDER_LIMIT && places->folders[index] != NULL; index++) {
        status = read_folder(repository, commit, places->folders[index], places->is_gitea, branch, &folder, refusal);
    }
    workflows->untold_count = folder.is_no_folder ? 1 : 0;
    workflows->file_count = folder.count;
    for (size_t index = 0; status == NAULA_OK && index < folder.count; index++) {
        status = sort_file(&folder, index, workflows);
    }
    release_folder(&folder);
    if (status != NAULA_OK) {
        commit_workflows_release(workflows);
    }
    return status;
}

static void release_names(char **names, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(names[index]);
    }
    naula_memory_release(names);
}

void commit_workflows_release(commit_workflows *workflows) {
    release_names(workflows->starting, workflows->starting_count);
    release_names(workflows->unreadable, workflows->unreadable_count);
    release_names(workflows->others, workflows->others_count);
    release_names(workflows->shared, workflows->shared_count);
    memset(workflows, 0, sizeof *workflows);
}

naula_status commit_workflows_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                   commit_workflows *workflows, naula_refusal *refusal) {
    const char *repository = NULL;
    memset(workflows, 0, sizeof *workflows);
    naula_status status = cli_history_holding(context->history, home, commit, &repository, refusal);
    return status == NAULA_OK ? commit_workflows_in(repository, home->provider, commit, branch, workflows, refusal)
                              : status;
}

static naula_status read_checks(cli_context *context, const naula_place *home, const char *commit, naula_check **checks,
                                size_t *count, naula_refusal *refusal) {
    const naula_provider *provider = naula_providers_find(context->providers, home->provider, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    const char *token = cli_credentials_token(context->credentials, home->provider, home->host);
    return provider->read_checks(provider->context, home->host, home->number, commit, token, checks, count, refusal);
}

/** Moves the checks that ran on another branch than `branch` behind the others, and answers how many are left in front. */
static size_t put_first(naula_check *checks, size_t count, const char *branch) {
    size_t kept = 0;
    for (size_t index = 0; index < count; index++) {
        if (checks[index].branch == NULL || strcmp(checks[index].branch, branch) == 0) {
            naula_check moved = checks[kept];
            checks[kept++] = checks[index];
            checks[index] = moved;
        }
    }
    return kept;
}

/**
 * Whether nothing more is to come for a commit that is untested: each workflow a push starts has a run, and the only ones
 * that did not pass were skipped whole. `*skipped` is one of these.
 */
static int is_skipped_for_good(const commit_workflows *workflows, const naula_check *checks, size_t count,
                               const naula_check **skipped) {
    *skipped = NULL;
    for (size_t index = 0; index < workflows->starting_count; index++) {
        judgement found = judge_one(workflows, workflows->starting[index], checks, count);
        if (!found.is_made) {
            return 0;
        }
        *skipped = found.verdict == COMMIT_UNTESTED ? found.decisive : *skipped;
    }
    return *skipped != NULL && workflows->unreadable_count == 0 && workflows->untold_count == 0;
}

static naula_status keep_answer(commit_verdict verdict, const naula_check *decisive, commit_answer *answer) {
    if (decisive != NULL && decisive->url != NULL) {
        answer->url = naula_memory_duplicate_text(decisive->url);
        if (answer->url == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    answer->verdict = verdict;
    answer->number = decisive == NULL ? 0 : decisive->number;
    answer->attempt = decisive == NULL ? 0 : decisive->attempt;
    return NAULA_OK;
}

static naula_status read_answer(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                int is_of_branch_alone, commit_answer *answer, naula_refusal *refusal) {
    commit_workflows workflows;
    naula_check *checks = NULL;
    size_t count = 0;
    memset(answer, 0, sizeof *answer);
    naula_status status = commit_workflows_read(context, home, commit, branch, &workflows, refusal);
    if (status == NAULA_OK) {
        status = read_checks(context, home, commit, &checks, &count, refusal);
    }
    if (status == NAULA_OK) {
        const naula_check *decisive = NULL;
        size_t judged = is_of_branch_alone ? put_first(checks, count, branch) : count;
        commit_verdict verdict = commit_judge(&workflows, checks, judged, &decisive);
        const naula_check *skipped = NULL;
        int is_skipped = verdict == COMMIT_UNTESTED && is_skipped_for_good(&workflows, checks, judged, &skipped);
        status = keep_answer(verdict, is_skipped ? skipped : decisive, answer);
        answer->is_skipped = is_skipped;
    }
    naula_check_list_release(checks, count);
    commit_workflows_release(&workflows);
    return status;
}

naula_status workflow_answers_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                   char *const *names, size_t name_count, workflow_answer *answers,
                                   naula_refusal *refusal) {
    commit_workflows told;
    naula_check *checks = NULL;
    size_t count = 0;
    memset(answers, 0, name_count * sizeof *answers);
    naula_status status = commit_workflows_read(context, home, commit, branch, &told, refusal);
    if (status == NAULA_OK) {
        status = read_checks(context, home, commit, &checks, &count, refusal);
    }
    size_t judged = status == NAULA_OK ? put_first(checks, count, branch) : 0;
    for (size_t index = 0; status == NAULA_OK && index < name_count; index++) {
        judgement found = judge_one(&told, names[index], checks, judged);
        const char *url = found.decisive == NULL ? NULL : found.decisive->url;
        answers[index].verdict = found.verdict;
        answers[index].url = url == NULL ? NULL : naula_memory_duplicate_text(url);
        status = url != NULL && answers[index].url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_check_list_release(checks, count);
    commit_workflows_release(&told);
    return status;
}

naula_status commit_answer_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                commit_answer *answer, naula_refusal *refusal) {
    return read_answer(context, home, commit, branch, 0, answer, refusal);
}

naula_status commit_answer_read_on(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                   commit_answer *answer, naula_refusal *refusal) {
    return read_answer(context, home, commit, branch, 1, answer, refusal);
}

naula_status commit_verdict_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                 commit_verdict *verdict, char **url, naula_refusal *refusal) {
    commit_answer answer;
    naula_status status = commit_answer_read(context, home, commit, branch, &answer, refusal);
    *verdict = answer.verdict;
    *url = answer.url;
    return status;
}
