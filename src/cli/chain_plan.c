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

/** Some of the chain's repos, `members` their indexes, with the dependencies among them alone. */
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

static naula_status link_member(const chain *chain, chain_graph *graph, size_t index) {
    const chain_repo *repo = &chain->repos[graph->members[index]];
    const naula_repo_file *file = &repo->resolution.file;
    chain_node *node = &graph->nodes[index];
    size_t count = repo->unread == NULL ? file->dependency_count : 0;
    node->name = repo->name;
    node->needs = naula_memory_allocate((count + 1) * sizeof *node->needs);
    if (node->needs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t each = 0; each < count; each++) {
        const naula_dependency *dependency = &file->dependencies[each];
        size_t need = is_edge(dependency) ? member_at(graph, chain_find(chain, dependency->reference.id)) : graph->count;
        if (need < graph->count) {
            node->needs[node->need_count++] = need;
        }
    }
    return NAULA_OK;
}

/** Links every repo, or with `is_moving` those that have something to move. */
static naula_status open_graph(const chain *chain, int is_moving, chain_graph *graph) {
    memset(graph, 0, sizeof *graph);
    graph->members = naula_memory_allocate((chain->repo_count + 1) * sizeof *graph->members);
    graph->nodes = naula_memory_allocate((chain->repo_count + 1) * sizeof *graph->nodes);
    if (graph->members == NULL || graph->nodes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(graph->nodes, 0, (chain->repo_count + 1) * sizeof *graph->nodes);
    for (size_t index = 0; index < chain->repo_count; index++) {
        if (!is_moving || chain->repos[index].move_count > 0) {
            graph->members[graph->count++] = index;
        }
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < graph->count; index++) {
        status = link_member(chain, graph, index);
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

/** Weighs the pins of the chain's repos step by step, so what a repo depends on is settled before it. */
static naula_status move_all(chain *chain, naula_refusal *refusal) {
    chain_graph graph;
    size_t last = 0;
    naula_status status = open_graph(chain, 0, &graph);
    for (size_t index = 0; status == NAULA_OK && index < graph.count; index++) {
        graph.nodes[index].is_start = chain->repos[index].is_start;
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

/**
 * Why no update of the repo can land whatever it holds, or NULL: none of the homes that serve its true tip would judge it,
 * or the one that serves it takes no push.
 */
static naula_status find_obstacle(chain *chain, const chain_repo *repo, char **obstacle) {
    const naula_resolution *resolution = &repo->resolution;
    *obstacle = NULL;
    if (cli_serving_repository(resolution)->archived) {
        *obstacle = cli_format("archived on its host, so nothing can be pushed to it");
        return *obstacle == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    for (size_t index = 0; index < resolution->home_count; index++) {
        naula_refusal refusal = cli_fresh_refusal();
        const char *why = NULL;
        if (resolution->repositories[index].clone_url == NULL || !cli_serves_true_tip(resolution, index)) {
            continue;
        }
        naula_status status = find_silence(chain, repo, &resolution->homes[index], &why, &refusal);
        if (status == NAULA_OUT_OF_MEMORY || (status == NAULA_OK && why == NULL)) {
            naula_memory_release(*obstacle);
            *obstacle = NULL;
            return status;
        }
        if (*obstacle == NULL) {
            chain->is_incomplete |= status != NAULA_OK;
            *obstacle = status == NAULA_OK ? cli_format("%s", why) : chain_reason(chain->context, repo->id, &refusal);
        }
        if (*obstacle == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

/** The repo the waiting one waits for: one left out itself, or waiting too. */
static const char *awaited_by(const chain_graph *graph, size_t index) {
    const chain_node *node = &graph->nodes[index];
    for (size_t need = 0; need < node->need_count; need++) {
        const chain_node *needed = &graph->nodes[node->needs[need]];
        if (needed->blocked != NULL || needed->is_waiting_on_blocked) {
            return needed->name;
        }
    }
    return "another";
}

/** Gives one repo its step or leaves it out. */
static naula_status settle(chain *chain, const chain_graph *graph, size_t index) {
    const chain_node *node = &graph->nodes[index];
    size_t repo = graph->members[index];
    if (node->blocked != NULL) {
        return chain_leave_out(chain, repo, cli_format("%s", node->blocked));
    }
    if (node->is_waiting_on_blocked) {
        return chain_leave_out(chain, repo, cli_format("waits for %s, which is left out", awaited_by(graph, index)));
    }
    chain->repos[repo].step = node->step;
    chain->step_count = node->step > chain->step_count ? node->step : chain->step_count;
    chain->landing_count++;
    return NAULA_OK;
}

static naula_status place_members(chain *chain, chain_graph *graph, char **obstacles, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < graph->count; index++) {
        status = find_obstacle(chain, &chain->repos[graph->members[index]], &obstacles[index]);
        graph->nodes[index].blocked = obstacles[index];
    }
    if (status == NAULA_OK) {
        status = chain_order(graph->nodes, graph->count, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < graph->count; index++) {
        status = settle(chain, graph, index);
    }
    return status;
}

/**
 * Gives every repo with something to move its step, or leaves it out.
 *
 * @implNote Ordered by those repos alone, so no step is empty, and one that cannot land but need not holds nobody up.
 */
static naula_status place_moving(chain *chain, naula_refusal *refusal) {
    chain_graph graph;
    naula_status status = open_graph(chain, 1, &graph);
    char **obstacles = naula_memory_allocate((graph.count + 1) * sizeof *obstacles);
    if (obstacles == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    } else {
        memset(obstacles, 0, (graph.count + 1) * sizeof *obstacles);
    }
    if (status == NAULA_OK) {
        status = place_members(chain, &graph, obstacles, refusal);
    }
    for (size_t index = 0; obstacles != NULL && index < graph.count; index++) {
        naula_memory_release(obstacles[index]);
    }
    naula_memory_release(obstacles);
    release_graph(&graph);
    return status;
}

static int moves_pin(const chain *chain, const chain_repo *repo, const naula_dependency *dependency) {
    size_t target = chain_find(chain, dependency->reference.id);
    for (size_t index = 0; is_edge(dependency) && index < repo->move_count; index++) {
        if (repo->moves[index].target == target && strcmp(repo->moves[index].from, dependency->commit) == 0) {
            return 1;
        }
    }
    return 0;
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
    chain->is_incomplete |= is_unproven(finding->code);
    return NAULA_OK;
}

static naula_status keep_errors(chain *chain, size_t repo, const check_findings *findings) {
    naula_status status = findings->out_of_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < findings->count; index++) {
        const check_finding *finding = &findings->items[index];
        status = finding->level == CHECK_ERROR ? keep_failure(chain, repo, finding) : NAULA_OK;
    }
    return status;
}

/**
 * Keeps what `naula check` refuses in the file as it stands, but for the pins the chain itself moves. The clone a pin is
 * fetched into is the one of naula's cache that holds the repo, never the checkout.
 */
static naula_status judge_file(chain *chain, size_t index) {
    const chain_repo *repo = &chain->repos[index];
    const naula_place *home = &repo->resolution.homes[cli_serving_home(&repo->resolution)];
    const naula_repo_file *file = &repo->resolution.file;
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
    if (status != NAULA_OK) {
        check_add(findings, CHECK_ERROR, "standard-unverifiable", "run it again once its home answers",
                  "its standards could not be judged: %s", refusal.detail);
    } else {
        check_implementations(&scope, file);
    }
    for (size_t each = 0; status == NAULA_OK && each < file->dependency_count; each++) {
        if (!moves_pin(chain, repo, &file->dependencies[each])) {
            check_unresolved_dependency_standard(&scope, &file->dependencies[each], each);
        }
    }
    status = status == NAULA_OUT_OF_MEMORY ? status : keep_errors(chain, index, findings);
    check_findings_release(findings);
    naula_memory_release(findings);
    return status;
}

static void count_current(chain *chain) {
    for (size_t index = 0; index < chain->repo_count; index++) {
        const chain_repo *repo = &chain->repos[index];
        chain->current_count +=
            repo->is_in_chain && repo->move_count == 0 && !repo->is_left_out && !repo->has_a_pin_left;
    }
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
    for (size_t index = 0; status == NAULA_OK && index < chain->repo_count; index++) {
        status = chain->repos[index].step > 0 ? judge_file(chain, index) : NAULA_OK;
    }
    count_current(chain);
    return status;
}
