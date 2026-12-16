#ifndef NAULA_WORKFLOW_PATTERN_H
#define NAULA_WORKFLOW_PATTERN_H

#include <stddef.h>

/** A pattern longer than this is not matched; the matcher's table grows with it. */
#define WORKFLOW_PATTERN_LIMIT 256

typedef enum workflow_pattern_answer {
    WORKFLOW_PATTERN_NO = 0,
    WORKFLOW_PATTERN_YES = 1,
    WORKFLOW_PATTERN_UNKNOWN = 2
} workflow_pattern_answer;

/**
 * Whether GitHub's filter pattern `pattern` (not NUL-terminated) matches the name `text`: `*` not over `/`, `**`, `?` and
 * `+` after the character before them, `[...]` of letters, digits and ranges within `a-z`, `A-Z`, `0-9`, and `\` to escape.
 * Time is linear in pattern times text. WORKFLOW_PATTERN_UNKNOWN: the pattern is not one of these forms, or its answer
 * depends on whether a double star followed by a slash may also match nothing, which GitHub documents for paths only.
 */
workflow_pattern_answer workflow_pattern_match(const char *pattern, size_t length, const char *text);

/** Whether `pattern` is in the forms workflow_pattern_match knows, whatever the text. */
int workflow_pattern_is_valid(const char *pattern, size_t length);

#endif
