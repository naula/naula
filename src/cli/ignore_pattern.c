#include "ignore_pattern.h"

#include <string.h>

#include "naula/memory.h"

typedef struct character_class {
    const char *name;
    const char *ranges;
} character_class;

/** Each class as pairs of a first and a last character. */
static const character_class CLASSES[] = {
    {"alnum", "09AZaz"}, {"alpha", "AZaz"},         {"blank", "  \t\t"},   {"cntrl", "\001\037\177\177"},
    {"digit", "09"},     {"graph", "!~"},           {"lower", "az"},       {"print", " ~"},
    {"punct", "!/:@[`{~"}, {"space", "\t\r  "},     {"upper", "AZ"},       {"xdigit", "09AFaf"},
};

static void add_range(uint8_t *set, unsigned char first, unsigned char last) {
    for (unsigned value = first; value <= last; value++) {
        set[value / 8] |= (uint8_t)(1U << (value % 8));
    }
}

static int is_in(const uint8_t *set, unsigned char character) {
    return (set[character / 8] >> (character % 8)) & 1;
}

static unsigned char lowercase(unsigned char character) {
    return character >= 'A' && character <= 'Z' ? (unsigned char)(character - 'A' + 'a') : character;
}

static unsigned char uppercase(unsigned char character) {
    return character >= 'a' && character <= 'z' ? (unsigned char)(character - 'a' + 'A') : character;
}

static int add_class(uint8_t *set, const char *name, size_t length) {
    for (size_t index = 0; index < sizeof CLASSES / sizeof CLASSES[0]; index++) {
        if (strlen(CLASSES[index].name) == length && memcmp(CLASSES[index].name, name, length) == 0) {
            for (const char *range = CLASSES[index].ranges; *range != '\0'; range += 2) {
                add_range(set, (unsigned char)range[0], (unsigned char)range[1]);
            }
            return 1;
        }
    }
    return 0;
}

/** Reads `[:name:]` at `at` and answers what follows it, `at` itself where it is none, NULL where git knows no such class. */
static const char *read_class(const char *at, const char *end, uint8_t *set) {
    if (end - at < 2 || at[0] != '[' || at[1] != ':') {
        return at;
    }
    const char *name = at + 2;
    const char *close = memchr(name, ']', (size_t)(end - name));
    if (close == NULL) {
        return NULL;
    }
    if (close == name || close[-1] != ':') {
        return at;
    }
    return add_class(set, name, (size_t)(close - 1 - name)) ? close + 1 : NULL;
}

/** One character of a set, a `\` before it taken off; NULL where the pattern ends first. */
static const char *read_member(const char *at, const char *end, unsigned char *member) {
    at += at < end && *at == '\\';
    if (at >= end) {
        return NULL;
    }
    *member = (unsigned char)*at;
    return at + 1;
}

/**
 * Reads the set behind a `[` and answers what follows its `]`, NULL for one that never closes. The first character of a range
 * counts on its own too, as in git, for a range that runs backwards.
 */
static const char *read_set(const char *at, const char *end, ignore_token *token) {
    token->is_negated = at < end && (*at == '!' || *at == '^');
    at += token->is_negated;
    for (int is_first = 1; at < end && (is_first || *at != ']'); is_first = 0) {
        const char *behind = read_class(at, end, token->ranges);
        if (behind != at) {
            if (behind == NULL) {
                return NULL;
            }
            at = behind;
            continue;
        }
        unsigned char first = 0;
        at = read_member(at, end, &first);
        unsigned char last = first;
        int is_range = at != NULL && end - at >= 2 && at[0] == '-' && at[1] != ']';
        if (is_range) {
            at = read_member(at + 1, end, &last);
        }
        if (at == NULL) {
            return NULL;
        }
        add_range(token->set, first, first);
        if (is_range) {
            add_range(token->ranges, first, last);
        }
    }
    return at < end ? at + 1 : NULL;
}

/** Reads the stars at `at`: two or more between slashes stand for folders, any others for characters of one name. */
static const char *read_stars(const char *text, const char *at, const char *end, size_t cut, ignore_pattern *pattern) {
    const char *behind = at;
    while (behind < end && *behind == '*') {
        behind++;
    }
    int is_at_a_start = at == text || at == text + cut || at[-1] == '/';
    int is_between_slashes = behind - at > 1 && is_at_a_start && (behind == end || *behind == '/');
    if (!is_between_slashes) {
        pattern->tokens[pattern->count++].kind = IGNORE_STAR;
        return behind;
    }
    if (behind == end) {
        pattern->tokens[pattern->count++].kind = IGNORE_REST;
        return behind;
    }
    pattern->tokens[pattern->count++].kind = IGNORE_FOLDERS;
    pattern->tokens[pattern->count++].kind = IGNORE_FOLDERS_INSIDE;
    return behind + 1;
}

/** Reads the token at `at` and answers what follows it, NULL for a pattern git lets name nothing. */
static const char *read_token(const char *text, const char *at, const char *end, size_t cut, ignore_pattern *pattern) {
    if (*at == '*') {
        return read_stars(text, at, end, cut, pattern);
    }
    ignore_token *token = &pattern->tokens[pattern->count++];
    if (*at == '?') {
        token->kind = IGNORE_ANY;
        return at + 1;
    }
    if (*at == '[') {
        token->kind = IGNORE_SET;
        return read_set(at + 1, end, token);
    }
    token->kind = IGNORE_CHARACTER;
    token->is_escaped = *at == '\\';
    return read_member(at, end, &token->character);
}

naula_status ignore_pattern_read(const char *text, size_t length, size_t cut, ignore_pattern *pattern) {
    const char *end = text + length;
    memset(pattern, 0, sizeof *pattern);
    if (length == 0) {
        return NAULA_OK;
    }
    pattern->tokens = naula_memory_allocate(length * sizeof *pattern->tokens);
    if (pattern->tokens == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(pattern->tokens, 0, length * sizeof *pattern->tokens);
    for (const char *at = text; at != NULL && at < end;) {
        at = read_token(text, at, end, cut, pattern);
        if (at == NULL) {
            pattern->count = 0;
        }
    }
    return NAULA_OK;
}

static int is_named(const ignore_token *token, unsigned char character, int ignores_case) {
    unsigned char held = ignores_case ? lowercase(character) : character;
    return is_in(token->set, held) || is_in(token->ranges, held) ||
           (ignores_case && is_in(token->ranges, uppercase(held)));
}

static int is_character(const ignore_token *token, unsigned char character, int ignores_case) {
    if (!ignores_case) {
        return token->character == character;
    }
    return (token->is_escaped ? token->character : lowercase(token->character)) == lowercase(character);
}

static int takes(const ignore_token *token, unsigned char character, int ignores_case) {
    switch (token->kind) {
        case IGNORE_CHARACTER:
            return is_character(token, character, ignores_case);
        case IGNORE_SET:
            return character != '/' && is_named(token, character, ignores_case) != token->is_negated;
        case IGNORE_REST:
        case IGNORE_FOLDERS_INSIDE:
            return 1;
        default:
            return character != '/';
    }
}

/** Marks the token `at` as the next to match, and with it each behind it that is reached without a character. */
static void enter(const ignore_pattern *pattern, size_t at, uint8_t *states) {
    while (!states[at]) {
        states[at] = 1;
        if (at == pattern->count) {
            return;
        }
        ignore_token_kind kind = pattern->tokens[at].kind;
        if (kind == IGNORE_FOLDERS) {
            states[at + 1] = 1;
            at += 2;
        } else if (kind == IGNORE_STAR || kind == IGNORE_REST) {
            at++;
        } else {
            return;
        }
    }
}

/** Moves on from the token `at` by a character it takes. */
static void step(const ignore_pattern *pattern, size_t at, unsigned char character, uint8_t *next) {
    ignore_token_kind kind = pattern->tokens[at].kind;
    if (kind == IGNORE_FOLDERS_INSIDE) {
        next[at] = 1;
        if (character == '/') {
            enter(pattern, at + 1, next);
        }
    } else if (kind == IGNORE_STAR || kind == IGNORE_REST) {
        enter(pattern, at, next);
    } else {
        enter(pattern, at + 1, next);
    }
}

int ignore_pattern_matches(const ignore_pattern *pattern, const char *text, int ignores_case, uint8_t *states) {
    size_t count = pattern->count;
    uint8_t *now = states;
    uint8_t *next = states + count + 1;
    if (count == 0) {
        return 0;
    }
    memset(now, 0, count + 1);
    enter(pattern, 0, now);
    for (; *text != '\0'; text++) {
        int is_alive = 0;
        memset(next, 0, count + 1);
        for (size_t at = 0; at < count; at++) {
            if (now[at] && pattern->tokens[at].kind != IGNORE_FOLDERS &&
                takes(&pattern->tokens[at], (unsigned char)*text, ignores_case)) {
                step(pattern, at, (unsigned char)*text, next);
                is_alive = 1;
            }
        }
        if (!is_alive) {
            return 0;
        }
        uint8_t *spent = now;
        now = next;
        next = spent;
    }
    return now[count];
}

void ignore_pattern_release(ignore_pattern *pattern) {
    naula_memory_release(pattern->tokens);
    memset(pattern, 0, sizeof *pattern);
}
