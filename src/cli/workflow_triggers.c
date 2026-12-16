#include "workflow_triggers.h"

#include <stdbool.h>
#include <string.h>

#include "workflow_pattern.h"
#include "workflow_reader.h"

static bool is_negation(workflow_word pattern) {
    return pattern.length > 0 && pattern.text[0] == '!';
}

/** Every pattern of the list in a form the matcher knows, reached by the branch or not, and not empty after a `!`. */
static bool patterns_are_known(const workflow_words *list, bool negation_allowed) {
    for (size_t index = 0; index < list->count; index++) {
        workflow_word pattern = list->items[index];
        bool negative = is_negation(pattern);
        if ((negative && !negation_allowed) ||
            !workflow_pattern_is_valid(pattern.text + (negative ? 1 : 0), pattern.length - (negative ? 1 : 0))) {
            return false;
        }
    }
    return true;
}

/** GitHub rejects a list of only `!` patterns. */
static bool has_positive(const workflow_words *list) {
    for (size_t index = 0; index < list->count; index++) {
        if (!is_negation(list->items[index])) {
            return true;
        }
    }
    return list->count == 0;
}

static bool filters_are_valid(const workflow_push_filters *filters) {
    bool exclusive = !(filters->branches.present && filters->branches_ignore.present) &&
                     !(filters->tags.present && filters->tags_ignore.present) &&
                     !(filters->paths.present && filters->paths_ignore.present);
    return exclusive && has_positive(&filters->branches) && has_positive(&filters->tags) &&
           has_positive(&filters->paths) && patterns_are_known(&filters->branches, true) &&
           patterns_are_known(&filters->branches_ignore, false) && patterns_are_known(&filters->tags, true) &&
           patterns_are_known(&filters->tags_ignore, false) && patterns_are_known(&filters->paths, true) &&
           patterns_are_known(&filters->paths_ignore, false);
}

/** The documented rule: in order, and a later pattern overrides. */
static workflow_pattern_answer branch_listed(const workflow_words *list, const char *branch) {
    workflow_pattern_answer listed = WORKFLOW_PATTERN_NO;
    for (size_t index = 0; index < list->count; index++) {
        workflow_word pattern = list->items[index];
        bool negative = is_negation(pattern);
        workflow_pattern_answer answer = workflow_pattern_match(
            pattern.text + (negative ? 1 : 0), pattern.length - (negative ? 1 : 0), branch);
        if (answer == WORKFLOW_PATTERN_UNKNOWN) {
            return answer;
        }
        if (answer == WORKFLOW_PATTERN_YES) {
            listed = negative ? WORKFLOW_PATTERN_NO : WORKFLOW_PATTERN_YES;
        }
    }
    return listed;
}

static workflow_pattern_answer branch_ignored(const workflow_words *list, const char *branch) {
    workflow_pattern_answer ignored = WORKFLOW_PATTERN_NO;
    for (size_t index = 0; index < list->count; index++) {
        workflow_pattern_answer answer =
            workflow_pattern_match(list->items[index].text, list->items[index].length, branch);
        if (answer == WORKFLOW_PATTERN_UNKNOWN) {
            return answer;
        }
        if (answer == WORKFLOW_PATTERN_YES) {
            ignored = WORKFLOW_PATTERN_YES;
        }
    }
    return ignored;
}

/** Whether a push to `branch` passes the branch and tag filters: YES, NO, or UNKNOWN. */
static workflow_pattern_answer branch_passes(const workflow_push_filters *filters, const char *branch) {
    if (filters->branches.present) {
        return branch_listed(&filters->branches, branch);
    }
    if (filters->branches_ignore.present) {
        workflow_pattern_answer ignored = branch_ignored(&filters->branches_ignore, branch);
        return ignored == WORKFLOW_PATTERN_UNKNOWN ? ignored
               : ignored == WORKFLOW_PATTERN_YES    ? WORKFLOW_PATTERN_NO
                                                    : WORKFLOW_PATTERN_YES;
    }
    bool only_tags = filters->tags.present || filters->tags_ignore.present;
    return only_tags ? WORKFLOW_PATTERN_NO : WORKFLOW_PATTERN_YES;
}

static workflow_start judge_push(const workflow_push_filters *filters, const char *branch) {
    if (!filters_are_valid(filters)) {
        return WORKFLOW_UNREADABLE;
    }
    workflow_pattern_answer passes = branch_passes(filters, branch);
    if (passes == WORKFLOW_PATTERN_UNKNOWN) {
        return WORKFLOW_UNREADABLE;
    }
    if (passes == WORKFLOW_PATTERN_NO) {
        return WORKFLOW_STARTS_NOT;
    }
    return filters->paths.present || filters->paths_ignore.present ? WORKFLOW_MAY_START : WORKFLOW_STARTS;
}

workflow_start workflow_starts_on_push(const uint8_t *bytes, size_t length, const char *branch) {
    workflow_events events;
    if (branch == NULL || branch[0] == '\0' || !workflow_read_events(bytes, length, &events)) {
        return WORKFLOW_UNREADABLE;
    }
    return events.pushes ? judge_push(&events.push, branch) : WORKFLOW_STARTS_NOT;
}
