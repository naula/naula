#include <inttypes.h>
#include <stdio.h>

#include "chain_decide.h"
#include "check.h"

#define MINUTE 60000
#define APPEAR (10 * MINUTE)
#define ANSWER (180 * MINUTE)
#define STANDS CHAIN_GROUND_STANDS
#define HELD CHAIN_GROUND_HELD
#define MOVED CHAIN_GROUND_MOVED
#define DROPPED CHAIN_GROUND_DROPPED
#define UNHEARD CHAIN_GROUND_UNHEARD

static const chain_limits limits = {APPEAR, ANSWER, 1, 3, 3};

/**
 * `wait` is waited, answered, ground, verdict, is rerunnable, is one pending, failed reruns, restarts, failed pushes,
 * is skipped, refused looks, is resting.
 */
typedef struct rule {
    const char *what;
    chain_wait wait;
    chain_action action;
} rule;

static const rule rules[] = {
    {"a commit that passed is landed", {MINUTE, MINUTE, STANDS, COMMIT_PASSED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_LAND},
    {"one that is on the working branch already too", {MINUTE, 0, HELD, COMMIT_PASSED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_LAND},
    {"one that passed after a rerun", {MINUTE, 0, STANDS, COMMIT_PASSED, 1, 0, 1, 0, 0, 0, 0, 0}, CHAIN_LAND},
    {"one that passed while a rerun was asked for", {MINUTE, 0, STANDS, COMMIT_PASSED, 1, 1, 1, 0, 0, 0, 0, 0}, CHAIN_LAND},
    {"one that passed though the time is over", {ANSWER * 2, 0, STANDS, COMMIT_PASSED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_LAND},

    {"a run that goes on is waited for",
     {ANSWER - 1, ANSWER - 1, STANDS, COMMIT_RUNNING, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"three hours long", {ANSWER, ANSWER, STANDS, COMMIT_RUNNING, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},
    {"on the working branch alike", {ANSWER, ANSWER, HELD, COMMIT_RUNNING, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},

    {"a failure is run again", {MINUTE, 0, STANDS, COMMIT_FAILED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_RERUN},
    {"once", {MINUTE, 0, STANDS, COMMIT_FAILED, 1, 0, 1, 0, 0, 0, 0, 0}, CHAIN_FAIL},
    {"the old failure still shown is no second one",
     {MINUTE, 0, STANDS, COMMIT_FAILED, 1, 1, 1, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"for three hours", {ANSWER, 0, STANDS, COMMIT_FAILED, 1, 1, 1, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},
    {"a failure nobody can run again stops", {MINUTE, 0, STANDS, COMMIT_FAILED, 0, 0, 0, 0, 0, 0, 0, 0}, CHAIN_FAIL},
    {"a failure no time is left for stops", {ANSWER, 0, STANDS, COMMIT_FAILED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_FAIL},

    {"a job no machine took is run again", {MINUTE, 0, STANDS, COMMIT_UNCLAIMED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_RERUN},
    {"however often a failure was", {MINUTE, 0, STANDS, COMMIT_UNCLAIMED, 1, 0, 9, 0, 0, 0, 0, 0}, CHAIN_RERUN},
    {"once the host shows the last rerun", {MINUTE, 0, STANDS, COMMIT_UNCLAIMED, 1, 1, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"until three hours are over", {ANSWER, 0, STANDS, COMMIT_UNCLAIMED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},
    {"and is no failure where nobody can", {MINUTE, 0, STANDS, COMMIT_UNCLAIMED, 0, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},

    {"a run has ten minutes to appear",
     {APPEAR - 1, APPEAR - 1, STANDS, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"and no more", {APPEAR, APPEAR, STANDS, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},
    {"from when its host first answered",
     {60 * MINUTE, MINUTE, STANDS, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"within the three hours", {ANSWER, MINUTE, STANDS, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},
    {"no CI is never a pass", {APPEAR - 1, APPEAR - 1, STANDS, COMMIT_WITHOUT_CI, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"however long", {APPEAR, APPEAR, STANDS, COMMIT_WITHOUT_CI, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},

    {"a silent host is waited for", {ANSWER - 1, 0, UNHEARD, COMMIT_UNTESTED, 0, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"three hours long", {ANSWER, 0, UNHEARD, COMMIT_UNTESTED, 0, 0, 0, 0, 0, 0, 0, 0}, CHAIN_UNANSWERED},
    {"and what it said before lands nothing", {MINUTE, 0, UNHEARD, COMMIT_PASSED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},

    {"a branch that moved starts again", {MINUTE, 0, MOVED, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_START_AGAIN},
    {"though the old commit passed", {MINUTE, 0, MOVED, COMMIT_PASSED, 1, 0, 0, 2, 0, 0, 0, 0}, CHAIN_START_AGAIN},
    {"and though the time is over", {ANSWER, 0, MOVED, COMMIT_PASSED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_START_AGAIN},
    {"three times at most", {MINUTE, 0, MOVED, COMMIT_PASSED, 1, 0, 0, 3, 0, 0, 0, 0}, CHAIN_FAIL},
    {"a deleted update is never landed", {MINUTE, 0, DROPPED, COMMIT_PASSED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_FAIL},

    {"a push that failed is tried again", {MINUTE, 0, STANDS, COMMIT_PASSED, 1, 0, 0, 0, 2, 0, 0, 0}, CHAIN_LAND},
    {"three times at most", {MINUTE, 0, STANDS, COMMIT_PASSED, 1, 0, 0, 0, 3, 0, 0, 0}, CHAIN_FAIL},
    {"and not once the commit failed", {MINUTE, 0, STANDS, COMMIT_FAILED, 1, 0, 1, 0, 1, 0, 0, 0}, CHAIN_FAIL},
    {"one that arrived all the same is a landing", {MINUTE, 0, HELD, COMMIT_PASSED, 1, 0, 0, 0, 3, 0, 0, 0}, CHAIN_LAND},

    {"CI that skipped all it has is left out",
     {MINUTE, 1, STANDS, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 1, 0, 0}, CHAIN_LEAVE_OUT},
    {"however late that is seen", {ANSWER, APPEAR, STANDS, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 1, 0, 0}, CHAIN_LEAVE_OUT},
    {"a host that refuses is asked again", {MINUTE, 0, UNHEARD, COMMIT_UNTESTED, 0, 0, 0, 0, 0, 0, 2, 0}, CHAIN_WAIT},
    {"three times at most", {MINUTE, 0, UNHEARD, COMMIT_UNTESTED, 0, 0, 0, 0, 0, 0, 3, 0}, CHAIN_FAIL},
    {"a pause before a push ends nothing", {ANSWER, 0, UNHEARD, COMMIT_PASSED, 1, 0, 0, 0, 1, 0, 0, 1}, CHAIN_WAIT},

    {"a clock that went back ends nothing", {-ANSWER, -APPEAR, STANDS, COMMIT_RUNNING, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"nor lets a run off", {-ANSWER, -APPEAR, STANDS, COMMIT_UNTESTED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"a verdict of no name is no pass", {MINUTE, MINUTE, STANDS, (commit_verdict)99, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
    {"and a ground of no name lands nothing",
     {MINUTE, 0, (chain_ground)99, COMMIT_PASSED, 1, 0, 0, 0, 0, 0, 0, 0}, CHAIN_WAIT},
};

static void every_rule_holds(void) {
    for (size_t index = 0; index < sizeof rules / sizeof rules[0]; index++) {
        chain_action action = chain_decide(&rules[index].wait, &limits);
        if (action != rules[index].action) {
            fprintf(stderr, "rule %zu, %s: action %d, expected %d\n", index, rules[index].what, (int)action,
                    (int)rules[index].action);
            check_failures++;
        }
    }
}

/** Whatever else is true of a wait, one look alone lands: the commit passed and the branches are where they have to be. */
static void nothing_but_a_pass_lands(void) {
    for (int ground = 0; ground <= 5; ground++) {
        for (int verdict = 0; verdict <= COMMIT_WITHOUT_CI + 1; verdict++) {
            for (unsigned flags = 0; flags < 64; flags++) {
                chain_wait wait = {flags & 1 ? ANSWER : MINUTE, flags & 2 ? APPEAR : 0, (chain_ground)ground,
                                   (commit_verdict)verdict, (flags & 4) != 0, (flags & 8) != 0, flags & 16 ? 1u : 0u,
                                   0, flags & 32 ? 3u : 0u, 0, 0, 0};
                int is_right = verdict == COMMIT_PASSED && (ground == HELD || (ground == STANDS && !(flags & 32)));
                CHECK((chain_decide(&wait, &limits) == CHAIN_LAND) == is_right);
            }
        }
    }
}

static void a_repo_starts_when_its_turn_comes(void) {
    CHECK(chain_decide_turn(0, 0, 0) == CHAIN_TURN_COMES);
    CHECK(chain_decide_turn(0, 0, 1) == CHAIN_TURN_WAITS);
    CHECK(chain_decide_turn(0, 1, 0) == CHAIN_TURN_NEVER_COMES);
    CHECK(chain_decide_turn(0, 1, 2) == CHAIN_TURN_NEVER_COMES);
    CHECK(chain_decide_turn(1, 1, 0) == CHAIN_TURN_COMES);
    CHECK(chain_decide_turn(1, 0, 0) == CHAIN_TURN_COMES);
}

static void expect_until(const char *detail, int64_t now, int64_t wanted) {
    int64_t until = chain_budget_until(detail, now);
    if (until != wanted) {
        fprintf(stderr, "\"%s\" at %" PRId64 ": until %" PRId64 ", expected %" PRId64 "\n", detail, now, until, wanted);
        check_failures++;
    }
}

static void a_spent_budget_is_waited_for(void) {
    static const int64_t noon = 1764936000;
    expect_until("GitHub is limiting this caller; its request budget resets at 2025-12-05T12:30:00Z", noon, noon + 1800);
    expect_until("its request budget resets at 2025-12-05T13:00:01Z", noon, noon + 3600);
    expect_until("its request budget resets at 2099-01-01T00:00:00Z", noon, noon + 3600);
    expect_until("a budget; it resets at 2024-02-29T00:00:01Z, and more", 1709164800, 1709164801);
    expect_until("its request budget resets at 2025-12-05T11:00:00Z", noon, 0);
    expect_until("its request budget resets at a time the host did not say", noon, 0);
    expect_until("its request budget resets at 2025-13-05T13:00:00Z", noon, 0);
    expect_until("its request budget resets at 2025-12-05T13:00", noon, 0);
    expect_until("its request budget resets at 99999-12-05T13:00:00Z", noon, 0);
    expect_until("", noon, 0);
    CHECK(chain_is_left_alone(noon + 1, noon) && chain_is_left_alone(noon + 3600, noon));
    CHECK(!chain_is_left_alone(noon, noon) && !chain_is_left_alone(0, noon));
    CHECK(!chain_is_left_alone(noon + 3601, noon));
}

static void time_asleep_is_lost(void) {
    CHECK(chain_lost_time(60000, 60000) == 0);
    CHECK(chain_lost_time(120001, 60000) == 0);
    CHECK(chain_lost_time(121000, 60000) == 1000);
    CHECK(chain_lost_time(4 * ANSWER, MINUTE) == 4 * ANSWER - 2 * MINUTE);
    CHECK(chain_lost_time(-5, 60000) == 0);
}

static void a_clock_that_goes_back_counts_nothing(void) {
    CHECK(chain_elapsed(1000, 5000) == 4000);
    CHECK(chain_elapsed(5000, 1000) == 0);
    CHECK(chain_elapsed(INT64_MAX, INT64_MIN) == 0);
    CHECK(chain_elapsed(INT64_MIN, INT64_MAX) == INT64_MAX);
}

int main(void) {
    every_rule_holds();
    nothing_but_a_pass_lands();
    a_repo_starts_when_its_turn_comes();
    a_spent_budget_is_waited_for();
    time_asleep_is_lost();
    a_clock_that_goes_back_counts_nothing();
    return check_summary("chain_decide_test");
}
