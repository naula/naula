#include <stdio.h>
#include <string.h>

#include "chain.h"
#include "chain_order.h"
#include "check_internal.h"
#include "commit_checks.h"
#include "naula/memory.h"
#include "nested.h"
#include "passed_commit.h"

/** A branch as an update makes it: what a push to it starts is all that can judge the update. */
#define UPDATE_BRANCH "naula-update/0"

/** Whether the chain orders the repo after what it depends on there; a pin held by its task waits for nothing. */
static int is_edge(const naula_dependency *dependency) {
    return dependency->reference.id != NULL && !nested_is_copied(dependency) &&
           naula_dependency_pinned(dependency) == NULL;
}

/** Some of the chain's repos, `members` their indexes, with what they need of each other. */
typedef struct chain_graph {
    size_t *members;
    size_t count;
    chain_node *nodes;
} chain_graph;

static void release_graph(chain_graph *graph) {
    for (size_t index = 0; graph->nodes != NULL && index < graph->count; index++) {
        naula_memory_release(graph->nodes[index].needs);
    }
    naula_memory_release(graph->nodes);
    naula_memory_release(graph->members);
}

static size_t member_at(const chain_graph *graph, size_t repo) {
    size_t index = 0;
    while (index < graph->count && graph->members[index] != repo) {
        index++;
    }
    return index;
}

/** Adds the member that is the repo `target`, if it is one. */
static void link_need(const chain *chain, chain_graph *graph, chain_node *node, size_t target) {
    size_t need = target < chain->repo_count ? member_at(graph, target) : graph->count;
    if (need < graph->count) {
        node->needs[node->need_count++] = need;
    }
}

/** Links what the file states, or with `is_settled` what weighing its pins found it must not go ahead of. */
static naula_status link_member(const chain *chain, chain_graph *graph, size_t index, int is_settled) {
    const chain_repo *repo = &chain->repos[graph->members[index]];
    const naula_repo_file *file = &repo->resolution.file;
    chain_node *node = &graph->nodes[index];
    size_t count = is_settled ? repo->need_count : repo->unread == NULL ? file->dependency_count : 0;
    node->name = repo->name;
    node->needs = naula_memory_allocate((count + 1) * sizeof *node->needs);
    if (node->needs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t each = 0; each < count; each++) {
        if (is_settled) {
            link_need(chain, graph, node, repo->needs[each]);
        } else if (is_edge(&file->dependencies[each])) {
            link_need(chain, graph, node, chain_find_target(chain, &file->dependencies[each]));
        }
    }
    return NAULA_OK;
}

/** The graph of the repos `is_member` marks, of all where it is NULL, by what weighing settled in the first case. */
static naula_status open_graph(const chain *chain, const int *is_member, chain_graph *graph) {
    memset(graph, 0, sizeof *graph);
    graph->members = naula_memory_allocate((chain->repo_count + 1) * sizeof *graph->members);
    graph->nodes = naula_memory_allocate((chain->repo_count + 1) * sizeof *graph->nodes);
    if (graph->members == NULL || graph->nodes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(graph->nodes, 0, (chain->repo_count + 1) * sizeof *graph->nodes);
    for (size_t index = 0; index < chain->repo_count; index++) {
        if (is_member == NULL || is_member[index]) {
            graph->members[graph->count++] = index;
        }
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < graph->count; index++) {
        status = link_member(chain, graph, index, is_member != NULL);
    }
    return status;
}

static naula_status move_step(chain *chain, const chain_graph *graph, size_t step) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < graph->count; index++) {
        if (graph->nodes[index].step == step && chain->repos[index].unread == NULL) {
            status = chain_move_pins(chain, index);
        }
    }
    return status;
}

/**
 * Weighs the pins of the chain's repos step by step, so what a repo depends on is settled before it.
 *
 * @implNote A repo that could not be read starts the chain as well: whether it is in it is not known, and what depends on
 * it has to wait for it.
 */
static naula_status move_all(chain *chain, naula_refusal *refusal) {
    chain_graph graph;
    size_t last = 0;
    naula_status status = open_graph(chain, NULL, &graph);
    for (size_t index = 0; status == NAULA_OK && index < graph.count; index++) {
        graph.nodes[index].is_start =
            chain->repos[index].is_start || (chain->has_starts && chain->repos[index].unread != NULL);
    }
    if (status == NAULA_OK) {
        status = chain_order(graph.nodes, graph.count, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < graph.count; index++) {
        chain->repos[index].is_in_chain = graph.nodes[index].step > 0;
        last = graph.nodes[index].step > last ? graph.nodes[index].step : last;
    }
    for (size_t step = 1; status == NAULA_OK && step <= last; step++) {
        status = move_step(chain, &graph, step);
    }
    release_graph(&graph);
    return status;
}

static const char *why_ci_is_silent(const commit_workflows *workflows) {
    if (workflows->untold_count > 0) {
        return "its CI's answers cannot be told apart, so it is never landed";
    }
    if (workflows->starting_count > 0) {
        return NULL;
    }
    if (workflows->unreadable_count > 0) {
        return "naula cannot read what starts its CI, so it is never landed";
    }
    if (workflows->may_start_count > 0) {
        return "its CI runs for some paths alone, so it is never landed";
    }
    return workflows->file_count == 0 ? "no CI, so it is never landed"
                                      : "its CI runs for named branches or other events alone, so it is never landed";
}

/** Why an update pushed to one home is judged by nothing there; `*why` NULL where a push starts CI that answers. */
static naula_status find_silence(chain *chain, const chain_repo *repo, const naula_place *home, const char **why,
                                 naula_refusal *refusal) {
    commit_workflows workflows;
    int tells = 0;
    naula_status status = passed_commit_host_tells(chain->context, home, &tells, refusal);
    *why = status == NAULA_OK && !tells ? "its host says nothing of CI, so it is never landed" : NULL;
    if (status == NAULA_OK && tells) {
        status = commit_workflows_read(chain->context, home, repo->resolution.true_tip, UPDATE_BRANCH, &workflows, refusal);
        if (status == NAULA_OK) {
            *why = why_ci_is_silent(&workflows);
            commit_workflows_release(&workflows);
        }
    }
    return status;
}

/** A home beside `serving` that serves the true tip and whose CI would answer, `home_count` for none. */
static naula_status find_other_judge(chain *chain, const chain_repo *repo, size_t serving, size_t *other) {
    const naula_resolution *resolution = &repo->resolution;
    for (*other = 0; *other < resolution->home_count; (*other)++) {
        naula_refusal ignored = cli_fresh_refusal();
        const char *why = NULL;
        if (*other == serving || !cli_serves_true_tip(resolution, *other)) {
            continue;
        }
        naula_status status = find_silence(chain, repo, &resolution->homes[*other], &why, &ignored);
        if (status == NAULA_OUT_OF_MEMORY || (status == NAULA_OK && why == NULL)) {
            return status;
        }
    }
    return NAULA_OK;
}

/** `why` the home updates go to says nothing, or where CI answers instead. NULL when memory ran out. */
static char *word_silence(const chain_repo *repo, size_t other, const char *why) {
    if (other == repo->resolution.home_count) {
        return cli_format("%s", why);
    }
    char *place = naula_place_text(&repo->resolution.homes[other]);
    char *words = place == NULL ? NULL
                                : cli_format("its CI answers at %s alone, and an update is pushed to %s, so it is never "
                                             "landed",
                                             place, repo->home);
    naula_memory_release(place);
    return words;
}

/**
 * Why no update of the repo can land whatever it holds, or NULL: the home that serves its true tip, where an update is
 * pushed, takes no push or has no CI that would judge it.
 */
static naula_status find_obstacle(chain *chain, const chain_repo *repo, char **obstacle) {
    const naula_resolution *resolution = &repo->resolution;
    size_t serving = cli_serving_home(resolution);
    naula_refusal refusal = cli_fresh_refusal();
    const char *why = NULL;
    *obstacle = NULL;
    if (resolution->repositories[serving].archived) {
        *obstacle = cli_format("archived on its host, so nothing can be pushed to it");
        return *obstacle == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_status status = find_silence(chain, repo, &resolution->homes[serving], &why, &refusal);
    if (status == NAULA_OUT_OF_MEMORY || (status == NAULA_OK && why == NULL)) {
        return status;
    }
    if (status != NAULA_OK) {
        *obstacle = chain_reason(chain->context, repo->id, &refusal);
        return *obstacle == NULL ? NAULA_OUT_OF_MEMORY : chain_note_unread(chain, repo->name, *obstacle);
    }
    size_t other = 0;
    status = find_other_judge(chain, repo, serving, &other);
    *obstacle = status == NAULA_OK ? word_silence(repo, other, why) : NULL;
    return *obstacle == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static const chain_move *move_of(const chain_repo *repo, size_t dependency) {
    for (size_t index = 0; index < repo->move_count; index++) {
        if (repo->moves[index].dependency == dependency) {
            return &repo->moves[index];
        }
    }
    return NULL;
}

static int is_judged_as_the_working_branch(void *ignored) {
    (void)ignored;
    return 1;
}

static int is_unproven(const char *code) {
    return strcmp(code, "standard-unverifiable") == 0 || strcmp(code, "standard-unresolved") == 0;
}

/** `text` with the id of every repo read here put as its name, which is what a person knows it by. */
static char *name_ids(const chain *chain, const char *text) {
    char *named = naula_memory_duplicate_text(text);
    for (size_t index = 0; named != NULL && index < chain->repo_count; index++) {
        const chain_repo *repo = &chain->repos[index];
        char *at = repo->home == NULL ? NULL : strstr(named, repo->id);
        if (at != NULL) {
            char *next = cli_format("%.*s%s%s", (int)(at - named), named, repo->name, at + strlen(repo->id));
            naula_memory_release(named);
            named = next;
            index--;
        }
    }
    return named;
}

static naula_status keep_failure(chain *chain, size_t repo, const check_finding *finding) {
    chain_failure *grown = chain_grow(chain->failures, chain->failure_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain->failures = grown;
    chain_failure *added = &grown[chain->failure_count];
    added->repo = repo;
    added->fix = finding->fix;
    added->detail = name_ids(chain, finding->detail);
    snprintf(added->code, sizeof added->code, "%s", finding->code);
    if (added->detail == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain->failure_count++;
    chain->repos[repo].would_fail = 1;
    return is_unproven(finding->code) ? chain_note_unread(chain, chain->repos[repo].name, added->detail) : NAULA_OK;
}

static naula_status keep_errors(chain *chain, size_t repo, const check_findings *findings) {
    naula_status status = findings->out_of_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < findings->count; index++) {
        const check_finding *finding = &findings->items[index];
        status = finding->level == CHECK_ERROR ? keep_failure(chain, repo, finding) : NAULA_OK;
    }
    return status;
}

/** The detail of a finding about a pin past its label, `dependencies[1] (git:...): `, which the plan's own line gives. */
static const char *without_label(const char *detail) {
    const char *end = strchr(detail, ')');
    return end == NULL ? detail : end + 1 + strspn(end + 1, ": ");
}

/** Says what `check` only warns of, that a standard could not be verified, and which no one may take for an answer. */
static naula_status list_unverified(chain *chain, size_t repo, const naula_dependency *dependency,
                                    const check_findings *findings, size_t first) {
    naula_status status = NAULA_OK;
    for (size_t index = first; status == NAULA_OK && index < findings->count; index++) {
        const check_finding *finding = &findings->items[index];
        if (finding->level != CHECK_ERROR && is_unproven(finding->code)) {
            char *detail = name_ids(chain, without_label(finding->detail));
            char *words = detail == NULL                     ? NULL
                          : dependency->reference.id != NULL ? cli_format("%s", detail)
                                                             : cli_format("%s; %s", CHAIN_NAMED_BY_URL, detail);
            status = words == NULL ? NAULA_OUT_OF_MEMORY : chain_list_unproven(chain, repo, dependency, words);
            naula_memory_release(words);
            naula_memory_release(detail);
        }
    }
    return status;
}

/** Judges one pin as `check` would; one whose repo custody does not vouch for is listed where weighing did not see it. */
static naula_status judge_pin(const check_standard_scope *scope, chain *chain, size_t repo, size_t index,
                              const naula_dependency *dependency) {
    size_t first = scope->findings->count;
    naula_refusal refusal = cli_fresh_refusal();
    naula_resolution resolution;
    if (dependency->reference.id == NULL) {
        check_url_dependency_standard(scope, dependency, index);
        return list_unverified(chain, repo, dependency, scope->findings, first);
    }
    naula_status status = cli_resolve(scope->context, &dependency->reference, &resolution, &refusal);
    if (status == NAULA_OK) {
        check_dependency_standard(scope, dependency, index, &resolution);
        status = list_unverified(chain, repo, dependency, scope->findings, first);
    } else if (status != NAULA_OUT_OF_MEMORY) {
        char *why = is_edge(dependency) ? NULL : chain_reason(chain->context, dependency->reference.id, &refusal);
        status = is_edge(dependency) ? NAULA_OK
                 : why == NULL       ? NAULA_OUT_OF_MEMORY
                                     : chain_list_unproven(chain, repo, dependency, why);
        naula_memory_release(why);
    }
    naula_resolution_release(&resolution);
    return status;
}

/** Judges the pins as the update would leave them; one whose new commit is yet to land has no file to judge. */
static naula_status judge_pins_of(const check_standard_scope *scope, chain *chain, size_t repo) {
    const naula_repo_file *file = &chain->repos[repo].resolution.file;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        const chain_move *move = move_of(&chain->repos[repo], index);
        naula_dependency dependency = file->dependencies[index];
        if (move != NULL && move->to[0] == '\0') {
            continue;
        }
        char to[65];
        if (move != NULL) {
            snprintf(to, sizeof to, "%s", move->to);
            dependency.commit = to;
        }
        status = judge_pin(scope, chain, repo, index, &dependency);
    }
    return status;
}

/**
 * Keeps what `naula check` would refuse in the file once its pins moved. The clone a pin is fetched into is the one of
 * naula's cache that holds the repo, never the checkout.
 */
static naula_status judge_file(chain *chain, size_t index) {
    const chain_repo *repo = &chain->repos[index];
    const naula_place *home = &repo->resolution.homes[cli_serving_home(&repo->resolution)];
    const char *repository = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        cli_history_holding(chain->context->history, home, repo->resolution.true_tip, &repository, &refusal);
    check_findings *findings = naula_memory_allocate(sizeof *findings);
    if (findings == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(findings, 0, sizeof *findings);
    check_standard_scope scope = {chain->context, repository, repo->id, home, is_judged_as_the_working_branch, NULL,
                                  findings};
    if (status == NAULA_OK) {
        check_implementations(&scope, &repo->resolution.file);
        status = judge_pins_of(&scope, chain, index);
    } else if (status != NAULA_OUT_OF_MEMORY) {
        check_add(findings, CHECK_ERROR, "standard-unverifiable", "run it again once its home answers",
                  "its standards could not be judged: %s", refusal.detail);
        status = NAULA_OK;
    }
    status = status == NAULA_OK ? keep_errors(chain, index, findings) : status;
    check_findings_release(findings);
    naula_memory_release(findings);
    return status;
}

static int is_among(char *const *names, size_t count, const char *name) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(names[index], name) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * Keeps the workflows a push to the working branch starts and one to an update branch does not, so that a person knows what
 * a landing is not tested by.
 *
 * @implNote Where a job skips itself on other branches, only its run tells, so nothing is said of that here.
 */
static naula_status find_later(chain *chain, chain_repo *repo, naula_refusal *refusal) {
    const naula_resolution *resolution = &repo->resolution;
    size_t serving = cli_serving_home(resolution);
    const naula_place *home = &resolution->homes[serving];
    const char *branch = NULL;
    commit_workflows own;
    commit_workflows update;
    memset(&own, 0, sizeof own);
    memset(&update, 0, sizeof update);
    naula_status status = passed_commit_branch(chain->context, resolution, serving, &branch, refusal);
    if (status == NAULA_OK) {
        status = commit_workflows_read(chain->context, home, resolution->true_tip, branch, &own, refusal);
    }
    if (status == NAULA_OK) {
        status = commit_workflows_read(chain->context, home, resolution->true_tip, UPDATE_BRANCH, &update, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < own.starting_count; index++) {
        if (!is_among(update.starting, update.starting_count, own.starting[index])) {
            status = chain_add_text(&repo->later, &repo->later_count, own.starting[index]);
        }
    }
    commit_workflows_release(&own);
    commit_workflows_release(&update);
    return status;
}

/** The repo the waiting one waits for: one that is left out, would fail, or waits too. */
static size_t awaited_by(const chain_graph *graph, const chain_node *node) {
    for (size_t need = 0; need < node->need_count; need++) {
        const chain_node *needed = &graph->nodes[node->needs[need]];
        if (needed->blocked != NULL || needed->is_waiting_on_blocked) {
            return graph->members[node->needs[need]];
        }
    }
    return graph->members[0];
}

/** Gives one repo its step or leaves it out; one that could not be read is left out already. */
static naula_status settle(chain *chain, const chain_graph *graph, size_t index) {
    const chain_node *node = &graph->nodes[index];
    size_t repo = graph->members[index];
    if (chain->repos[repo].unread != NULL) {
        return NAULA_OK;
    }
    if (node->is_waiting_on_blocked) {
        const chain_repo *awaited = &chain->repos[awaited_by(graph, node)];
        return chain_leave_out(chain, repo, cli_format("waits for %s, which %s", awaited->name,
                                                       awaited->would_fail && !awaited->is_left_out ? "would fail"
                                                                                                    : "is left out"));
    }
    if (node->blocked != NULL) {
        return chain->repos[repo].would_fail ? NAULA_OK : chain_leave_out(chain, repo, cli_format("%s", node->blocked));
    }
    chain->repos[repo].step = node->step;
    chain->step_count = node->step > chain->step_count ? node->step : chain->step_count;
    chain->landing_count++;
    return NAULA_OK;
}

/** find_later, with a repo of which that cannot be read left out as any other. */
static naula_status name_later(chain *chain, size_t repo, chain_node *node, char **obstacle) {
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = find_later(chain, &chain->repos[repo], &refusal);
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    *obstacle = chain_reason(chain->context, chain->repos[repo].id, &refusal);
    node->blocked = *obstacle;
    return *obstacle == NULL ? NAULA_OUT_OF_MEMORY : chain_note_unread(chain, chain->repos[repo].name, *obstacle);
}

/** Why the repo is not started, NULL for one that is or that only has to be there for what waits for it. */
static naula_status block(chain *chain, size_t repo, chain_node *node, char **obstacle) {
    const chain_repo *blocked = &chain->repos[repo];
    if (blocked->unread != NULL || blocked->doubt != NULL) {
        node->blocked = blocked->unread != NULL ? blocked->unread : blocked->doubt;
        return NAULA_OK;
    }
    if (blocked->move_count == 0) {
        return NAULA_OK;
    }
    naula_status status = find_obstacle(chain, blocked, obstacle);
    node->blocked = *obstacle;
    if (status == NAULA_OK && *obstacle == NULL) {
        status = judge_file(chain, repo);
        node->blocked = chain->repos[repo].would_fail ? "it would fail" : NULL;
    }
    return status == NAULA_OK && node->blocked == NULL ? name_later(chain, repo, node, obstacle) : status;
}

/** Settles by steps, so that what a repo waits for is named by what became of it. */
static naula_status settle_all(chain *chain, const chain_graph *graph) {
    size_t last = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < graph->count; index++) {
        last = graph->nodes[index].step > last ? graph->nodes[index].step : last;
    }
    for (size_t step = 1; step <= last; step++) {
        for (size_t index = 0; status == NAULA_OK && index < graph->count; index++) {
            status = graph->nodes[index].step == step ? settle(chain, graph, index) : NAULA_OK;
        }
    }
    return status;
}

static naula_status place_members(chain *chain, chain_graph *graph, char **obstacles, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < graph->count; index++) {
        status = block(chain, graph->members[index], &graph->nodes[index], &obstacles[index]);
    }
    if (status == NAULA_OK) {
        status = chain_order(graph->nodes, graph->count, refusal);
    }
    return status == NAULA_OK ? settle_all(chain, graph) : status;
}

/**
 * Marks the repos the order is about: those with something to move, those nothing sure is known of, and whatever needs one
 * of these, though it has nothing to move itself as far as anyone can tell.
 */
static void mark_members(const chain *chain, int *is_member) {
    int is_changed = 1;
    for (size_t index = 0; index < chain->repo_count; index++) {
        const chain_repo *repo = &chain->repos[index];
        is_member[index] = repo->unread != NULL || repo->doubt != NULL || repo->move_count > 0;
    }
    while (is_changed) {
        is_changed = 0;
        for (size_t index = 0; index < chain->repo_count; index++) {
            for (size_t need = 0; !is_member[index] && need < chain->repos[index].need_count; need++) {
                is_member[index] = is_member[chain->repos[index].needs[need]];
                is_changed |= is_member[index];
            }
        }
    }
}

/**
 * Gives every repo with something to move its step, or leaves it out.
 *
 * @implNote Ordered by those repos alone, so no step is empty, and one that cannot land but need not holds nobody up.
 */
static naula_status place_moving(chain *chain, naula_refusal *refusal) {
    chain_graph graph;
    memset(&graph, 0, sizeof graph);
    int *is_member = naula_memory_allocate((chain->repo_count + 1) * sizeof *is_member);
    char **obstacles = naula_memory_allocate((chain->repo_count + 1) * sizeof *obstacles);
    naula_status status = is_member == NULL || obstacles == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        memset(obstacles, 0, (chain->repo_count + 1) * sizeof *obstacles);
        mark_members(chain, is_member);
        status = open_graph(chain, is_member, &graph);
    }
    if (status == NAULA_OK) {
        status = place_members(chain, &graph, obstacles, refusal);
    }
    for (size_t index = 0; obstacles != NULL && index < graph.count; index++) {
        naula_memory_release(obstacles[index]);
    }
    naula_memory_release(obstacles);
    naula_memory_release(is_member);
    release_graph(&graph);
    return status;
}

static void count_current(chain *chain) {
    for (size_t index = 0; index < chain->repo_count; index++) {
        const chain_repo *repo = &chain->repos[index];
        chain->current_count +=
            repo->is_in_chain && repo->move_count == 0 && !repo->is_left_out && !repo->has_a_pin_left;
    }
}

static int compare_names(const void *left, const void *right) {
    return strcmp(((const chain_unmoved *)left)->name, ((const chain_unmoved *)right)->name);
}

static int compare_left_out(const void *left, const void *right) {
    size_t one = ((const chain_left_out *)left)->repo;
    size_t other = ((const chain_left_out *)right)->repo;
    return one < other ? -1 : one > other;
}

static int compare_failures(const void *left, const void *right) {
    size_t one = ((const chain_failure *)left)->repo;
    size_t other = ((const chain_failure *)right)->repo;
    return one < other ? -1 : one > other;
}

/** Sorts each list by name, as the repos themselves are, so that nothing hangs on the order the pins were weighed in. */
static naula_status sort_lists(chain *chain) {
    naula_status status = chain_sort(chain->left_out, chain->left_out_count, sizeof *chain->left_out, compare_left_out);
    if (status == NAULA_OK) {
        status = chain_sort(chain->held, chain->held_count, sizeof *chain->held, compare_left_out);
    }
    if (status == NAULA_OK) {
        status = chain_sort(chain->failures, chain->failure_count, sizeof *chain->failures, compare_failures);
    }
    return status == NAULA_OK ? chain_sort(chain->unmoved, chain->unmoved_count, sizeof *chain->unmoved, compare_names)
                              : status;
}

naula_status chain_plan(chain *chain, naula_refusal *refusal) {
    naula_status status = move_all(chain, refusal);
    if (status == NAULA_OK) {
        status = place_moving(chain, refusal);
    }
    if (status == NAULA_OK) {
        status = chain_leave_pinned(chain);
    }
    if (status == NAULA_OK) {
        status = chain_list_copies(chain);
    }
    if (status == NAULA_OK) {
        status = chain_list_urls(chain);
    }
    count_current(chain);
    return status == NAULA_OK ? sort_lists(chain) : status;
}
