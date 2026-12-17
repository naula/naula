#include <stdio.h>
#include <string.h>

#include "chain_order.h"
#include "check.h"
#include "memory_testing.h"

#define NODE_LIMIT 8
#define NEED_LIMIT 4

static chain_node nodes[NODE_LIMIT];
static size_t needs[NODE_LIMIT][NEED_LIMIT];
static naula_refusal refusal;

static void start(size_t count) {
    static const char *const names[NODE_LIMIT] = {"a", "b", "c", "d", "e", "f", "g", "h"};
    memset(nodes, 0, sizeof nodes);
    memset(needs, 0, sizeof needs);
    memset(&refusal, 0, sizeof refusal);
    for (size_t index = 0; index < count; index++) {
        nodes[index].name = names[index];
        nodes[index].needs = needs[index];
        nodes[index].step = 99;
        nodes[index].is_waiting_on_blocked = 99;
    }
}

static void need(size_t node, size_t other) {
    needs[node][nodes[node].need_count++] = other;
}

static void expect_steps(size_t count, const size_t *steps) {
    for (size_t index = 0; index < count; index++) {
        if (nodes[index].step != steps[index]) {
            fprintf(stderr, "%s: step %zu, expected %zu\n", nodes[index].name, nodes[index].step, steps[index]);
            check_failures++;
        }
    }
}

static void expect_waiting(size_t count, const int *waiting) {
    for (size_t index = 0; index < count; index++) {
        if (nodes[index].is_waiting_on_blocked != waiting[index]) {
            fprintf(stderr, "%s: waiting %d, expected %d\n", nodes[index].name, nodes[index].is_waiting_on_blocked,
                    waiting[index]);
            check_failures++;
        }
    }
}

static void expect_cycle(size_t count, const char *detail) {
    CHECK(chain_order(nodes, count, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "dependency-cycle", "cycle code");
    check_text(refusal.detail, detail, "cycle detail");
    CHECK(refusal.fix != NULL);
}

static void a_diamond_shares_the_middle_step(void) {
    static const size_t steps[] = {1, 2, 2, 3};
    static const int waiting[] = {0, 0, 0, 0};
    start(4);
    need(1, 0);
    need(2, 0);
    need(3, 1);
    need(3, 2);
    CHECK(chain_order(nodes, 4, &refusal) == NAULA_OK);
    expect_steps(4, steps);
    expect_waiting(4, waiting);
}

static void a_step_is_the_longest_way(void) {
    static const size_t steps[] = {1, 2, 3, 4};
    start(4);
    need(1, 0);
    need(2, 1);
    need(3, 0);
    need(3, 2);
    CHECK(chain_order(nodes, 4, &refusal) == NAULA_OK);
    expect_steps(4, steps);
}

static void repos_that_do_not_need_each_other_share_a_step(void) {
    static const size_t steps[] = {1, 1, 1};
    start(3);
    CHECK(chain_order(nodes, 3, &refusal) == NAULA_OK);
    expect_steps(3, steps);
}

static void a_need_listed_twice_counts_once(void) {
    static const size_t steps[] = {1, 2};
    start(2);
    need(1, 0);
    need(1, 0);
    CHECK(chain_order(nodes, 2, &refusal) == NAULA_OK);
    expect_steps(2, steps);
}

static void two_starts_where_one_needs_the_other_come_in_order(void) {
    static const size_t steps[] = {0, 1, 2, 3, 0};
    start(5);
    need(1, 0);
    need(2, 1);
    need(3, 2);
    nodes[1].is_start = 1;
    nodes[2].is_start = 1;
    CHECK(chain_order(nodes, 5, &refusal) == NAULA_OK);
    expect_steps(5, steps);
}

static void a_start_is_the_chain_with_what_reaches_it(void) {
    static const size_t steps[] = {0, 1, 2, 0, 3};
    start(5);
    need(1, 0);
    need(2, 1);
    need(4, 2);
    nodes[1].is_start = 1;
    CHECK(chain_order(nodes, 5, &refusal) == NAULA_OK);
    expect_steps(5, steps);
}

static void a_cycle_of_three_is_named_in_order(void) {
    start(3);
    need(0, 1);
    need(1, 2);
    need(2, 0);
    expect_cycle(3, "a needs b needs c needs a");
}

static void a_cycle_is_named_from_inside_when_a_repo_leads_into_it(void) {
    start(4);
    need(0, 1);
    need(1, 2);
    need(2, 3);
    need(3, 2);
    expect_cycle(4, "c needs d needs c");
}

static void a_self_dependency_is_a_cycle(void) {
    start(2);
    need(1, 1);
    expect_cycle(2, "b needs b");
}

static void a_cycle_outside_the_chain_is_none_of_its_business(void) {
    static const size_t steps[] = {1, 2, 0, 0};
    start(4);
    need(1, 0);
    need(2, 3);
    need(3, 2);
    nodes[0].is_start = 1;
    CHECK(chain_order(nodes, 4, &refusal) == NAULA_OK);
    expect_steps(4, steps);
}

static void a_cycle_that_reaches_a_start_is_refused(void) {
    start(3);
    need(1, 0);
    need(1, 2);
    need(2, 1);
    nodes[0].is_start = 1;
    expect_cycle(3, "b needs c needs b");
}

static void a_blocked_repo_in_the_middle_holds_back_what_needs_it(void) {
    static const size_t steps[] = {1, 2, 3, 4};
    static const int waiting[] = {0, 0, 1, 1};
    start(4);
    need(1, 0);
    need(2, 1);
    need(3, 2);
    nodes[1].blocked = "no CI";
    CHECK(chain_order(nodes, 4, &refusal) == NAULA_OK);
    expect_steps(4, steps);
    expect_waiting(4, waiting);
}

static void a_blocked_repo_that_needs_a_blocked_one_waits(void) {
    static const int waiting[] = {0, 1, 1};
    start(3);
    need(1, 0);
    need(2, 1);
    nodes[0].blocked = "pinned";
    nodes[1].blocked = "no CI";
    CHECK(chain_order(nodes, 3, &refusal) == NAULA_OK);
    expect_waiting(3, waiting);
}

static void a_blocked_repo_outside_the_chain_blocks_nothing(void) {
    static const size_t steps[] = {0, 1, 2};
    static const int waiting[] = {0, 0, 0};
    start(3);
    need(1, 0);
    need(2, 1);
    nodes[0].blocked = "no CI";
    nodes[1].is_start = 1;
    CHECK(chain_order(nodes, 3, &refusal) == NAULA_OK);
    expect_steps(3, steps);
    expect_waiting(3, waiting);
}

static void a_blocked_start_still_has_its_step(void) {
    static const size_t steps[] = {1, 2};
    static const int waiting[] = {0, 1};
    start(2);
    need(1, 0);
    nodes[0].blocked = "no CI";
    nodes[0].is_start = 1;
    CHECK(chain_order(nodes, 2, &refusal) == NAULA_OK);
    expect_steps(2, steps);
    expect_waiting(2, waiting);
}

static void an_index_out_of_range_is_an_argument_error(void) {
    start(2);
    need(1, 2);
    CHECK(chain_order(nodes, 2, &refusal) == NAULA_MALFORMED);
    CHECK(refusal.code[0] != '\0' && refusal.fix != NULL);
}

static void no_repos_is_an_empty_order(void) {
    CHECK(chain_order(NULL, 0, &refusal) == NAULA_OK);
}

static void a_long_line_is_ordered_without_recursion(void) {
    enum { LENGTH = 20000 };
    static chain_node line[LENGTH];
    static size_t line_needs[LENGTH];
    for (size_t index = 0; index < LENGTH; index++) {
        line[index].name = "r";
        line[index].needs = &line_needs[index];
        line[index].need_count = index == 0 ? 0 : 1;
        line_needs[index] = index == 0 ? 0 : index - 1;
    }
    CHECK(chain_order(line, LENGTH, &refusal) == NAULA_OK);
    CHECK(line[0].step == 1 && line[LENGTH - 1].step == LENGTH);
}

static void every_allocation_failure_is_answered_and_nothing_leaks(void) {
    uint64_t attempts;
    start(4);
    need(1, 0);
    need(2, 0);
    need(3, 1);
    need(3, 2);
    nodes[0].is_start = 1;
    naula_memory_fail_at(0);
    CHECK(chain_order(nodes, 4, &refusal) == NAULA_OK);
    attempts = naula_memory_attempts();
    CHECK(attempts > 0);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        naula_memory_fail_at(attempt);
        CHECK(chain_order(nodes, 4, &refusal) == NAULA_OUT_OF_MEMORY);
    }
    naula_memory_fail_at(0);
    CHECK(naula_memory_live_blocks() == 0);
}

int main(void) {
    a_diamond_shares_the_middle_step();
    a_step_is_the_longest_way();
    repos_that_do_not_need_each_other_share_a_step();
    a_need_listed_twice_counts_once();
    two_starts_where_one_needs_the_other_come_in_order();
    a_start_is_the_chain_with_what_reaches_it();
    a_cycle_of_three_is_named_in_order();
    a_cycle_is_named_from_inside_when_a_repo_leads_into_it();
    a_self_dependency_is_a_cycle();
    a_cycle_outside_the_chain_is_none_of_its_business();
    a_cycle_that_reaches_a_start_is_refused();
    a_blocked_repo_in_the_middle_holds_back_what_needs_it();
    a_blocked_repo_that_needs_a_blocked_one_waits();
    a_blocked_repo_outside_the_chain_blocks_nothing();
    a_blocked_start_still_has_its_step();
    an_index_out_of_range_is_an_argument_error();
    no_repos_is_an_empty_order();
    a_long_line_is_ordered_without_recursion();
    every_allocation_failure_is_answered_and_nothing_leaks();
    return check_summary("chain_order_test");
}
