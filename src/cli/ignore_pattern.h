#ifndef NAULA_IGNORE_PATTERN_H
#define NAULA_IGNORE_PATTERN_H

#include <stddef.h>
#include <stdint.h>

#include "naula/status.h"

typedef enum ignore_token_kind {
    IGNORE_CHARACTER,
    /** `?`: any character but `/`. */
    IGNORE_ANY,
    /** `[...]`: a character of `set` or `ranges`, or with `is_negated` one that is not, and never `/`. */
    IGNORE_SET,
    /** `*`: any number of characters but `/`. */
    IGNORE_STAR,
    /** A last `**` behind a `/`: whatever follows. */
    IGNORE_REST,
    /** `**` with a `/` behind it: no folder at all, or the IGNORE_FOLDERS_INSIDE after it. */
    IGNORE_FOLDERS,
    IGNORE_FOLDERS_INSIDE
} ignore_token_kind;

typedef struct ignore_token {
    ignore_token_kind kind;
    unsigned char character;
    /** Behind a `\`: where letters are read alike git still holds it as written against a small letter. */
    int is_escaped;
    int is_negated;
    /** The characters named one by one, which git holds against the small letter alone where letters are read alike. */
    uint8_t set[32];
    /** Those a range or a class names, held against both letters. */
    uint8_t ranges[32];
} ignore_token;

/** One pattern of a .gitignore as git's wildmatch reads it, `count` 0 for one that names nothing. */
typedef struct ignore_pattern {
    ignore_token *tokens;
    size_t count;
} ignore_pattern;

/** Reads a pattern; `**` stands for folders at its start, behind a `/`, and `cut` characters after the start. */
naula_status ignore_pattern_read(const char *text, size_t length, size_t cut, ignore_pattern *pattern);

/**
 * Whether the pattern stands for all of `text`. `states` has room for two flags for each token and two more, so the time is
 * bounded by the two lengths however many stars there are.
 */
int ignore_pattern_matches(const ignore_pattern *pattern, const char *text, int ignores_case, uint8_t *states);

void ignore_pattern_release(ignore_pattern *pattern);

#endif
