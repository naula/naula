#include "workflow_pattern.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { ATOM_LIMIT = 2 * WORKFLOW_PATTERN_LIMIT, SLASH_VARIANT_LIMIT = 4, SET_BYTES = 32 };

typedef enum repeat { REPEAT_ONCE = 0, REPEAT_OPTIONAL, REPEAT_ANY } repeat;

typedef struct atom {
    uint8_t members[SET_BYTES];
    repeat repeat;
} atom;

typedef struct compiled {
    atom atoms[ATOM_LIMIT];
    size_t count;
} compiled;

static void add_member(atom *target, unsigned char letter) {
    target->members[letter / 8] = (uint8_t)(target->members[letter / 8] | (1u << (letter % 8)));
}

static bool has_member(const atom *target, unsigned char letter) {
    return (target->members[letter / 8] >> (letter % 8)) & 1u;
}

static bool is_alphanumeric(char letter) {
    return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9');
}

static bool same_class(char first, char last) {
    return (first >= 'a' && last <= 'z') || (first >= 'A' && last <= 'Z') || (first >= '0' && last <= '9');
}

static bool read_set(const char *pattern, size_t length, size_t *at, atom *target) {
    size_t index = *at + 1;
    size_t members = 0;
    while (index < length && pattern[index] != ']') {
        if (!is_alphanumeric(pattern[index])) {
            return false;
        }
        if (index + 2 < length && pattern[index + 1] == '-' && pattern[index + 2] != ']') {
            if (!same_class(pattern[index], pattern[index + 2]) || pattern[index + 2] < pattern[index]) {
                return false;
            }
            for (int letter = (unsigned char)pattern[index]; letter <= (unsigned char)pattern[index + 2]; letter++) {
                add_member(target, (unsigned char)letter);
            }
            index += 3;
        } else {
            add_member(target, (unsigned char)pattern[index++]);
        }
        members++;
    }
    *at = index + 1;
    return index < length && members > 0;
}

static bool read_atom(const char *pattern, size_t length, size_t *at, atom *target) {
    char first = pattern[*at];
    if (first == '[') {
        return read_set(pattern, length, at, target);
    }
    if (first == '?' || first == '+' || (first == '\\' && *at + 1 == length)) {
        return false;
    }
    if (first == '\\') {
        (*at)++;
        first = pattern[*at];
    }
    add_member(target, (unsigned char)first);
    (*at)++;
    return true;
}

static void add_star(compiled *program, size_t stars) {
    atom *target = &program->atoms[program->count++];
    memset(target->members, 0xFF, SET_BYTES);
    if (stars == 1) {
        target->members['/' / 8] = (uint8_t)(target->members['/' / 8] & ~(1u << ('/' % 8)));
    }
    target->repeat = REPEAT_ANY;
}

static bool add_counted(compiled *program, const char *pattern, size_t length, size_t *at) {
    atom *target = &program->atoms[program->count];
    if (!read_atom(pattern, length, at, target)) {
        return false;
    }
    char quantifier = *at < length ? pattern[*at] : 0;
    program->count++;
    if (quantifier == '?') {
        target->repeat = REPEAT_OPTIONAL;
        (*at)++;
    } else if (quantifier == '+') {
        program->atoms[program->count] = *target;
        program->atoms[program->count++].repeat = REPEAT_ANY;
        (*at)++;
    }
    return true;
}

static bool compile(const char *pattern, size_t length, compiled *program) {
    size_t at = 0;
    program->count = 0;
    if (length == 0 || length > WORKFLOW_PATTERN_LIMIT) {
        return false;
    }
    while (at < length) {
        memset(&program->atoms[program->count], 0, sizeof program->atoms[0]);
        if (pattern[at] == '*') {
            size_t stars = 0;
            for (; at < length && pattern[at] == '*'; at++) {
                stars++;
            }
            add_star(program, stars);
        } else if (!add_counted(program, pattern, length, &at)) {
            return false;
        }
    }
    return true;
}

static void follow_skips(const compiled *program, bool *states) {
    for (size_t index = 0; index < program->count; index++) {
        if (states[index] && program->atoms[index].repeat != REPEAT_ONCE) {
            states[index + 1] = true;
        }
    }
}

/** The positions in the pattern the text so far can be at, one row, so the work is pattern times text. */
static bool accepts(const compiled *program, const char *text) {
    bool now[ATOM_LIMIT + 1] = {true};
    bool later[ATOM_LIMIT + 1];
    follow_skips(program, now);
    for (; *text != '\0'; text++) {
        memset(later, 0, sizeof later);
        for (size_t index = 0; index < program->count; index++) {
            if (now[index] && has_member(&program->atoms[index], (unsigned char)*text)) {
                later[program->atoms[index].repeat == REPEAT_ANY ? index : index + 1] = true;
            }
        }
        follow_skips(program, later);
        memcpy(now, later, sizeof now);
    }
    return now[program->count];
}

static workflow_pattern_answer match_exactly(const char *pattern, size_t length, const char *text) {
    compiled program;
    if (!compile(pattern, length, &program)) {
        return WORKFLOW_PATTERN_UNKNOWN;
    }
    return accepts(&program, text) ? WORKFLOW_PATTERN_YES : WORKFLOW_PATTERN_NO;
}

static size_t find_slash_stars(const char *pattern, size_t length, size_t *starts) {
    size_t found = 0;
    for (size_t at = 0; at + 3 <= length;) {
        if (memcmp(pattern + at, "**/", 3) == 0) {
            if (found == SLASH_VARIANT_LIMIT) {
                return found + 1;
            }
            starts[found++] = at;
            at += 3;
        } else {
            at++;
        }
    }
    return found;
}

static size_t without_slash_stars(const char *pattern, size_t length, const size_t *starts, size_t count, unsigned mask,
                                  char *variant) {
    size_t written = 0;
    size_t at = 0;
    for (size_t index = 0; index < count; index++) {
        if ((mask >> index) & 1u) {
            memcpy(variant + written, pattern + at, starts[index] - at);
            written += starts[index] - at;
            at = starts[index] + 3;
        }
    }
    memcpy(variant + written, pattern + at, length - at);
    return written + length - at;
}

workflow_pattern_answer workflow_pattern_match(const char *pattern, size_t length, const char *text) {
    size_t starts[SLASH_VARIANT_LIMIT + 1];
    workflow_pattern_answer exact = match_exactly(pattern, length, text);
    if (exact == WORKFLOW_PATTERN_UNKNOWN) {
        return exact;
    }
    size_t count = find_slash_stars(pattern, length, starts);
    if (count > SLASH_VARIANT_LIMIT) {
        return WORKFLOW_PATTERN_UNKNOWN;
    }
    if (exact == WORKFLOW_PATTERN_YES) {
        return exact;
    }
    for (unsigned mask = 1; mask < (1u << count); mask++) {
        char variant[WORKFLOW_PATTERN_LIMIT];
        size_t variant_length = without_slash_stars(pattern, length, starts, count, mask, variant);
        workflow_pattern_answer answer = match_exactly(variant, variant_length, text);
        if (answer != WORKFLOW_PATTERN_NO) {
            return WORKFLOW_PATTERN_UNKNOWN;
        }
    }
    return WORKFLOW_PATTERN_NO;
}

int workflow_pattern_is_valid(const char *pattern, size_t length) {
    size_t starts[SLASH_VARIANT_LIMIT + 1];
    compiled program;
    return compile(pattern, length, &program) && find_slash_stars(pattern, length, starts) <= SLASH_VARIANT_LIMIT;
}
