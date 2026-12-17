#include "chain_decide.h"

#include <stdio.h>
#include <string.h>

#define SECONDS_A_DAY 86400
#define LONGEST_BUDGET_SECONDS 3600

static chain_action wait_for_answer(const chain_wait *wait, const chain_limits *limits) {
    return wait->waited_ms >= limits->answer_ms ? CHAIN_UNANSWERED : CHAIN_WAIT;
}

static chain_action decide_failure(const chain_wait *wait, const chain_limits *limits) {
    if (wait->is_rerun_pending) {
        return wait_for_answer(wait, limits);
    }
    int may_run_again = wait->is_rerunnable && wait->failed_reruns < limits->failed_reruns;
    return may_run_again && wait->waited_ms < limits->answer_ms ? CHAIN_RERUN : CHAIN_FAIL;
}

static chain_action decide_unclaimed(const chain_wait *wait, const chain_limits *limits) {
    int may_run_again = wait->is_rerunnable && !wait->is_rerun_pending && wait->waited_ms < limits->answer_ms;
    return may_run_again ? CHAIN_RERUN : wait_for_answer(wait, limits);
}

static chain_action decide_pass(const chain_wait *wait, const chain_limits *limits) {
    int is_refused = wait->ground == CHAIN_GROUND_STANDS && wait->failed_pushes >= limits->tries;
    return is_refused ? CHAIN_FAIL : CHAIN_LAND;
}

static chain_action decide_by_verdict(const chain_wait *wait, const chain_limits *limits) {
    switch (wait->verdict) {
        case COMMIT_PASSED:
            return decide_pass(wait, limits);
        case COMMIT_FAILED:
            return decide_failure(wait, limits);
        case COMMIT_UNCLAIMED:
            return decide_unclaimed(wait, limits);
        case COMMIT_UNTESTED:
        case COMMIT_WITHOUT_CI:
            if (wait->is_skipped) {
                return CHAIN_LEAVE_OUT;
            }
            return wait->answered_ms >= limits->appear_ms ? CHAIN_UNANSWERED : wait_for_answer(wait, limits);
        default:
            return wait_for_answer(wait, limits);
    }
}

chain_action chain_decide(const chain_wait *wait, const chain_limits *limits) {
    if (wait->is_resting) {
        return CHAIN_WAIT;
    }
    switch (wait->ground) {
        case CHAIN_GROUND_STANDS:
        case CHAIN_GROUND_HELD:
            return decide_by_verdict(wait, limits);
        case CHAIN_GROUND_MOVED:
            return wait->restarts < limits->restarts ? CHAIN_START_AGAIN : CHAIN_FAIL;
        case CHAIN_GROUND_DROPPED:
            return CHAIN_FAIL;
        default:
            return wait->refused_looks >= limits->tries ? CHAIN_FAIL : wait_for_answer(wait, limits);
    }
}

chain_turn chain_decide_turn(int is_begun, int is_stopped, size_t open_needs) {
    if (is_begun) {
        return CHAIN_TURN_COMES;
    }
    if (is_stopped) {
        return CHAIN_TURN_NEVER_COMES;
    }
    return open_needs > 0 ? CHAIN_TURN_WAITS : CHAIN_TURN_COMES;
}

int64_t chain_elapsed(int64_t since, int64_t now) {
    if (now <= since) {
        return 0;
    }
    return since < 0 && now > INT64_MAX + since ? INT64_MAX : now - since;
}

int64_t chain_lost_time(int64_t paused_ms, int64_t poll_ms) {
    return paused_ms / 2 > poll_ms ? paused_ms - 2 * poll_ms : 0;
}

/** The days from 1970 to the first of March of `year`, and from there on, so that a leap day is the last of its year. */
static int64_t days_since_1970(int64_t year, int month, int day) {
    int64_t from_march = month > 2 ? month - 3 : month + 9;
    int64_t of_year = year - (month <= 2);
    return of_year * 365 + of_year / 4 - of_year / 100 + of_year / 400 + (153 * from_march + 2) / 5 + day - 719469;
}

/** @implNote A refusal has no member for the time, so it is read from the one form naula's providers write it in. */
int64_t chain_budget_until(const char *detail, int64_t now) {
    static const char before[] = "resets at ";
    const char *at = strstr(detail, before);
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    char zone = '\0';
    if (at == NULL || sscanf(at + sizeof before - 1, "%4d-%2d-%2dT%2d:%2d:%2d%c", &year, &month, &day, &hour, &minute,
                             &second, &zone) != 7 || zone != 'Z' || year < 1970 || month < 1 || month > 12 || day < 1) {
        return 0;
    }
    int64_t time = days_since_1970(year, month, day) * SECONDS_A_DAY + hour * 3600 + minute * 60 + second;
    int64_t left = chain_elapsed(now, time);
    return left == 0 ? 0 : now + (left < LONGEST_BUDGET_SECONDS ? left : LONGEST_BUDGET_SECONDS);
}

int chain_is_left_alone(int64_t until, int64_t now) {
    return now < until && until - now <= LONGEST_BUDGET_SECONDS;
}
