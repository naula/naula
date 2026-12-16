#include "workflow_triggers.h"

#include <stdbool.h>
#include <string.h>

enum { LINE_LIMIT = 512, ITEM_LIMIT = 128 };

typedef struct source_line {
    const char *text;
    size_t length;
    size_t indent;
    bool tabbed;
} source_line;

/** What follows the top-level `on` key: `lines[0]` is the rest of the key's own line, the others are its indented lines. */
typedef struct region {
    source_line lines[LINE_LIMIT];
    size_t count;
} region;

typedef struct word {
    const char *text;
    size_t length;
} word;

typedef struct word_list {
    word items[ITEM_LIMIT];
    size_t count;
    bool present;
} word_list;

typedef struct push_filters {
    word_list branches;
    word_list branches_ignore;
    word_list tags;
    word_list tags_ignore;
    word_list paths;
    word_list paths_ignore;
} push_filters;

typedef enum scalar_mode { SCALAR_BLOCK, SCALAR_FLOW, SCALAR_KEY } scalar_mode;

typedef struct char_set {
    bool member[256];
} char_set;

static bool word_is(word value, const char *expected) {
    return value.length == strlen(expected) && memcmp(value.text, expected, value.length) == 0;
}

static bool is_blank(char letter) {
    return letter == ' ' || letter == '\t';
}

static size_t comment_start(const char *text, size_t length) {
    char quote = 0;
    for (size_t index = 0; index < length; index++) {
        char letter = text[index];
        if (quote != 0) {
            if (quote == '"' && letter == '\\') {
                index++;
            } else if (letter == quote) {
                quote = 0;
            }
        } else if ((letter == '"' || letter == '\'') && (index == 0 || strchr(" [,{:-", text[index - 1]) != NULL)) {
            quote = letter;
        } else if (letter == '#' && (index == 0 || text[index - 1] == ' ' || text[index - 1] == '\t')) {
            return index;
        }
    }
    return length;
}

/** Reads the line at `*position` without its comment, its line end and its blanks at either end. 0 at the end. */
static bool next_line(const uint8_t *bytes, size_t length, size_t *position, source_line *line) {
    if (*position >= length) {
        return false;
    }
    const char *start = (const char *)bytes + *position;
    size_t available = length - *position;
    const char *newline = memchr(start, '\n', available);
    size_t span = newline == NULL ? available : (size_t)(newline - start);
    *position += newline == NULL ? available : span + 1;
    while (span > 0 && start[span - 1] == '\r') {
        span--;
    }
    size_t offset = 0;
    line->tabbed = false;
    while (offset < span && is_blank(start[offset])) {
        line->tabbed = line->tabbed || start[offset] == '\t';
        offset++;
    }
    line->indent = offset;
    size_t end = offset + comment_start(start + offset, span - offset);
    while (end > offset && is_blank(start[end - 1])) {
        end--;
    }
    line->text = start + offset;
    line->length = end - offset;
    return true;
}

static bool is_item(const source_line *line) {
    return line->length > 0 && line->text[0] == '-' && (line->length == 1 || line->text[1] == ' ');
}

static size_t skip_blanks(const source_line *line, size_t offset) {
    while (offset < line->length && line->text[offset] == ' ') {
        offset++;
    }
    return offset;
}

static bool plain_may_start(const char *text, size_t length, scalar_mode mode) {
    char first = text[0];
    if (strchr("&*!|>%@`[{", first) != NULL || (mode == SCALAR_FLOW && strchr(",]}", first) != NULL)) {
        return false;
    }
    bool indicator = first == '-' || first == '?';
    return !indicator || (length > 1 && text[1] != ' ');
}

static bool read_quoted(const char *text, size_t length, size_t *offset, word *scalar) {
    char quote = text[*offset];
    size_t start = *offset + 1;
    const char *close = memchr(text + start, quote, length - start);
    if (close == NULL) {
        return false;
    }
    size_t end = (size_t)(close - text);
    bool escaped = quote == '"' ? memchr(text + start, '\\', end - start) != NULL
                                : (end + 1 < length && text[end + 1] == '\'');
    scalar->text = text + start;
    scalar->length = end - start;
    *offset = end + 1;
    return !escaped;
}

static bool read_plain(const char *text, size_t length, size_t *offset, scalar_mode mode, word *scalar) {
    size_t start = *offset;
    if (!plain_may_start(text + start, length - start, mode)) {
        return false;
    }
    size_t end = start;
    for (; end < length; end++) {
        char letter = text[end];
        bool colon = letter == ':' && (end + 1 == length || text[end + 1] == ' ');
        if (colon && mode == SCALAR_KEY) {
            break;
        }
        if (colon || (mode == SCALAR_FLOW && strchr("[{}", letter) != NULL)) {
            return false;
        }
        if (mode == SCALAR_FLOW && (letter == ',' || letter == ']')) {
            break;
        }
    }
    *offset = end;
    while (end > start && text[end - 1] == ' ') {
        end--;
    }
    scalar->text = text + start;
    scalar->length = end - start;
    return end > start;
}

/** A quoted or plain word at `*offset`, left at the first character after it. Escapes, tags and anchors are refused. */
static bool read_scalar(const source_line *line, size_t *offset, scalar_mode mode, word *scalar) {
    if (*offset >= line->length) {
        return false;
    }
    char first = line->text[*offset];
    if (first == '"' || first == '\'') {
        return read_quoted(line->text, line->length, offset, scalar);
    }
    return read_plain(line->text, line->length, offset, mode, scalar);
}

static bool add_item(word_list *list, word item) {
    if (list->count == ITEM_LIMIT) {
        return false;
    }
    list->items[list->count++] = item;
    return true;
}

static bool read_block_item(const source_line *line, word_list *list) {
    size_t offset = skip_blanks(line, 1);
    word item;
    if (!read_scalar(line, &offset, SCALAR_BLOCK, &item) || skip_blanks(line, offset) != line->length) {
        return false;
    }
    return add_item(list, item);
}

/** The `-` items from line `first` on, deeper than `parent_indent` or at it; stops at the first line that is not one. */
static bool read_block_list(const region *source, size_t first, size_t parent_indent, word_list *list, size_t *next) {
    size_t item_indent = 0;
    size_t index = first;
    for (; index < source->count; index++) {
        const source_line *line = &source->lines[index];
        bool belongs = line->indent > parent_indent || (line->indent == parent_indent && is_item(line));
        if (!belongs) {
            break;
        }
        if (index == first) {
            item_indent = line->indent;
        }
        if (line->indent != item_indent || !is_item(line) || !read_block_item(line, list)) {
            return false;
        }
    }
    *next = index;
    return list->count > 0;
}

typedef struct cursor {
    const region *source;
    size_t line;
    size_t offset;
} cursor;

/** The next character, a blank at a line end, and 0 past the region. */
static char cursor_peek(const cursor *place) {
    if (place->line >= place->source->count) {
        return 0;
    }
    const source_line *line = &place->source->lines[place->line];
    return place->offset < line->length ? line->text[place->offset] : ' ';
}

static void cursor_advance(cursor *place) {
    const source_line *line = &place->source->lines[place->line];
    if (place->offset < line->length) {
        place->offset++;
    } else {
        place->line++;
        place->offset = 0;
    }
}

static void cursor_skip_blanks(cursor *place) {
    while (cursor_peek(place) == ' ') {
        cursor_advance(place);
    }
}

static bool read_flow_item(cursor *place, word_list *list) {
    const source_line *line = &place->source->lines[place->line];
    word item;
    if (!read_scalar(line, &place->offset, SCALAR_FLOW, &item)) {
        return false;
    }
    return add_item(list, item);
}

/** `[a, 'b', "c"]` over any number of lines; what follows the `]` on its line must be nothing. */
static bool read_flow_list(const region *source, size_t line_index, size_t offset, word_list *list, size_t *next) {
    cursor place = {source, line_index, offset + 1};
    for (;;) {
        cursor_skip_blanks(&place);
        char letter = cursor_peek(&place);
        if (letter == 0 || letter == ',') {
            return false;
        }
        if (letter == ']') {
            break;
        }
        if (!read_flow_item(&place, list)) {
            return false;
        }
        cursor_skip_blanks(&place);
        letter = cursor_peek(&place);
        if (letter == ',') {
            cursor_advance(&place);
        } else if (letter != ']') {
            return false;
        }
    }
    cursor_advance(&place);
    if (place.offset != source->lines[place.line].length) {
        return false;
    }
    *next = place.line + 1;
    return list->count > 0;
}

static bool read_inline_scalar(const region *source, size_t line_index, size_t offset, word_list *list, size_t *next) {
    const source_line *line = &source->lines[line_index];
    word item;
    if (!read_scalar(line, &offset, SCALAR_BLOCK, &item) || skip_blanks(line, offset) != line->length) {
        return false;
    }
    *next = line_index + 1;
    return add_item(list, item);
}

/**
 * The value of the key whose line is `line_index` and whose value starts at `offset`: a word, a flow list or a block
 * list below it. `next` is the first line after it.
 */
static bool read_value_list(const region *source, size_t line_index, size_t offset, size_t key_indent, word_list *list,
                            size_t *next) {
    const source_line *line = &source->lines[line_index];
    if (list->present) {
        return false;
    }
    list->present = true;
    offset = skip_blanks(line, offset);
    if (offset == line->length) {
        return read_block_list(source, line_index + 1, key_indent, list, next);
    }
    if (line->text[offset] == '[') {
        return read_flow_list(source, line_index, offset, list, next);
    }
    return read_inline_scalar(source, line_index, offset, list, next);
}

static bool read_key(const source_line *line, word *key, size_t *after_colon) {
    size_t offset = 0;
    if (!read_scalar(line, &offset, SCALAR_KEY, key) || offset >= line->length || line->text[offset] != ':') {
        return false;
    }
    *after_colon = offset + 1;
    return *after_colon == line->length || line->text[*after_colon] == ' ';
}

static bool includes_word(const word_list *list, const char *expected) {
    for (size_t index = 0; index < list->count; index++) {
        if (word_is(list->items[index], expected)) {
            return true;
        }
    }
    return false;
}

static bool is_alphanumeric(char letter) {
    return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9');
}

static bool same_class(char first, char last) {
    return (first >= 'a' && last <= 'z') || (first >= 'A' && last <= 'Z') || (first >= '0' && last <= '9');
}

/** `[...]` of letters, digits and ranges within one of `a-z`, `A-Z`, `0-9`; the only forms GitHub documents. */
static bool read_set(const char *pattern, const char *end, char_set *set, const char **after) {
    memset(set, 0, sizeof *set);
    const char *at = pattern + 1;
    size_t members = 0;
    while (at < end && *at != ']') {
        if (!is_alphanumeric(*at)) {
            return false;
        }
        if (at + 2 < end && at[1] == '-' && at[2] != ']') {
            if (!same_class(*at, at[2]) || at[2] < *at) {
                return false;
            }
            for (int letter = (unsigned char)*at; letter <= (unsigned char)at[2]; letter++) {
                set->member[letter] = true;
            }
            at += 3;
        } else {
            set->member[(unsigned char)*at++] = true;
        }
        members++;
    }
    *after = at + 1;
    return at < end && members > 0;
}

static bool read_atom(const char **pattern, const char *end, char_set *atom) {
    char first = **pattern;
    if (first == '[') {
        return read_set(*pattern, end, atom, pattern);
    }
    if (first == '?' || first == '+' || (first == '\\' && *pattern + 1 == end)) {
        return false;
    }
    memset(atom, 0, sizeof *atom);
    if (first == '\\') {
        (*pattern)++;
        first = **pattern;
    }
    atom->member[(unsigned char)first] = true;
    (*pattern)++;
    return true;
}

static bool glob_match(const char *pattern, const char *end, const char *text, bool *unsupported);

static bool match_stars(const char *pattern, const char *end, const char *text, bool *unsupported) {
    size_t stars = 0;
    while (pattern < end && *pattern == '*') {
        pattern++;
        stars++;
    }
    for (;; text++) {
        if (glob_match(pattern, end, text, unsupported)) {
            return true;
        }
        if (*unsupported || *text == '\0' || (stars == 1 && *text == '/')) {
            return false;
        }
    }
}

static bool match_repeated(const char *pattern, const char *end, const char *text, const char_set *atom, char quantifier,
                           bool *unsupported) {
    size_t run = 0;
    while (text[run] != '\0' && atom->member[(unsigned char)text[run]]) {
        run++;
    }
    size_t least = quantifier == '?' ? 0 : 1;
    size_t most = quantifier == '?' && run > 1 ? 1 : run;
    for (size_t count = most; count >= least; count--) {
        if (glob_match(pattern, end, text + count, unsupported)) {
            return true;
        }
        if (*unsupported || count == 0) {
            break;
        }
    }
    return false;
}

/** GitHub's filter pattern: `*` not over `/`, `**`, `?` and `+` on the character before, `[...]`, `\` to escape. */
static bool glob_match(const char *pattern, const char *end, const char *text, bool *unsupported) {
    while (pattern < end) {
        if (*pattern == '*') {
            return match_stars(pattern, end, text, unsupported);
        }
        char_set atom;
        if (!read_atom(&pattern, end, &atom)) {
            *unsupported = true;
            return false;
        }
        char quantifier = pattern < end && (*pattern == '?' || *pattern == '+') ? *pattern++ : 0;
        if (quantifier != 0) {
            return match_repeated(pattern, end, text, &atom, quantifier, unsupported);
        }
        if (!atom.member[(unsigned char)*text]) {
            return false;
        }
        text++;
    }
    return *text == '\0';
}

static bool is_negation(word pattern) {
    return pattern.length > 0 && pattern.text[0] == '!';
}

/** The documented rule: in order, a later pattern overrides, and a list of only `!` patterns is invalid. */
static bool branch_listed(const word_list *list, const char *branch, bool *unsupported) {
    bool listed = false;
    bool positive_seen = false;
    for (size_t index = 0; index < list->count; index++) {
        word pattern = list->items[index];
        bool negative = is_negation(pattern);
        const char *body = pattern.text + (negative ? 1 : 0);
        const char *end = pattern.text + pattern.length;
        if (body == end) {
            *unsupported = true;
            return false;
        }
        positive_seen = positive_seen || !negative;
        if (glob_match(body, end, branch, unsupported)) {
            listed = !negative;
        }
    }
    *unsupported = *unsupported || !positive_seen;
    return listed;
}

static bool branch_ignored(const word_list *list, const char *branch, bool *unsupported) {
    bool ignored = false;
    for (size_t index = 0; index < list->count; index++) {
        word pattern = list->items[index];
        if (is_negation(pattern)) {
            *unsupported = true;
            return false;
        }
        ignored = glob_match(pattern.text, pattern.text + pattern.length, branch, unsupported) || ignored;
    }
    return ignored;
}

static bool has_positive(const word_list *list) {
    for (size_t index = 0; index < list->count; index++) {
        if (!is_negation(list->items[index])) {
            return true;
        }
    }
    return list->count == 0;
}

static bool filters_are_valid(const push_filters *filters) {
    bool exclusive = !(filters->branches.present && filters->branches_ignore.present) &&
                     !(filters->tags.present && filters->tags_ignore.present) &&
                     !(filters->paths.present && filters->paths_ignore.present);
    return exclusive && has_positive(&filters->branches) && has_positive(&filters->tags) && has_positive(&filters->paths);
}

static workflow_start judge_push(const push_filters *filters, const char *branch) {
    if (!filters_are_valid(filters)) {
        return WORKFLOW_UNREADABLE;
    }
    bool path_filtered = filters->paths.present || filters->paths_ignore.present;
    bool branch_filtered = filters->branches.present || filters->branches_ignore.present;
    bool tag_filtered = filters->tags.present || filters->tags_ignore.present;
    bool unsupported = false;
    bool starts = true;
    if (branch_filtered) {
        starts = filters->branches.present ? branch_listed(&filters->branches, branch, &unsupported)
                                           : !branch_ignored(&filters->branches_ignore, branch, &unsupported);
    } else if (tag_filtered) {
        starts = false;
    }
    if (unsupported) {
        return WORKFLOW_UNREADABLE;
    }
    if (!starts) {
        return WORKFLOW_STARTS_NOT;
    }
    return path_filtered ? WORKFLOW_MAY_START : WORKFLOW_STARTS;
}

static word_list *filter_named(push_filters *filters, word key) {
    static const char *const names[] = {"branches", "branches-ignore", "tags", "tags-ignore", "paths", "paths-ignore"};
    word_list *const lists[] = {&filters->branches, &filters->branches_ignore, &filters->tags,
                                &filters->tags_ignore, &filters->paths, &filters->paths_ignore};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        if (word_is(key, names[index])) {
            return lists[index];
        }
    }
    return NULL;
}

/** The keys of `push` in lines `first` up to `end`, all at one indent deeper than `parent_indent`. */
static bool read_push_filters(const region *source, size_t first, size_t end, size_t parent_indent, push_filters *filters) {
    size_t indent = source->lines[first].indent;
    size_t index = first;
    if (indent <= parent_indent) {
        return false;
    }
    while (index < end) {
        const source_line *line = &source->lines[index];
        word key;
        size_t offset;
        word_list *list = NULL;
        if (line->indent != indent || !read_key(line, &key, &offset) || (list = filter_named(filters, key)) == NULL ||
            !read_value_list(source, index, offset, indent, list, &index) || index > end) {
            return false;
        }
    }
    return true;
}

static workflow_start read_event_mapping(const region *source, const char *branch) {
    size_t indent = source->lines[1].indent;
    size_t push_line = 0;
    if (indent == 0) {
        return WORKFLOW_UNREADABLE;
    }
    for (size_t index = 1; index < source->count; index++) {
        const source_line *line = &source->lines[index];
        word key;
        size_t offset;
        if (line->indent < indent) {
            return WORKFLOW_UNREADABLE;
        }
        if (line->indent > indent) {
            continue;
        }
        if (!read_key(line, &key, &offset)) {
            return WORKFLOW_UNREADABLE;
        }
        if (word_is(key, "push")) {
            if (push_line != 0 || skip_blanks(line, offset) != line->length) {
                return WORKFLOW_UNREADABLE;
            }
            push_line = index;
        }
    }
    if (push_line == 0) {
        return WORKFLOW_STARTS_NOT;
    }
    size_t end = push_line + 1;
    while (end < source->count && source->lines[end].indent > indent) {
        end++;
    }
    push_filters filters;
    memset(&filters, 0, sizeof filters);
    if (end > push_line + 1 && !read_push_filters(source, push_line + 1, end, indent, &filters)) {
        return WORKFLOW_UNREADABLE;
    }
    return judge_push(&filters, branch);
}

static workflow_start read_event_list(const region *source) {
    word_list events;
    size_t next = 0;
    memset(&events, 0, sizeof events);
    if (source->lines[0].length > 0) {
        events.present = true;
        bool read = source->lines[0].text[0] == '['
                        ? read_flow_list(source, 0, 0, &events, &next)
                        : read_inline_scalar(source, 0, 0, &events, &next);
        if (!read || next != source->count) {
            return WORKFLOW_UNREADABLE;
        }
    } else if (!read_block_list(source, 1, 0, &events, &next) || next != source->count) {
        return WORKFLOW_UNREADABLE;
    }
    return includes_word(&events, "push") ? WORKFLOW_STARTS : WORKFLOW_STARTS_NOT;
}

static workflow_start read_on(const region *source, const char *branch) {
    for (size_t index = 0; index < source->count; index++) {
        if (source->lines[index].tabbed) {
            return WORKFLOW_UNREADABLE;
        }
    }
    if (source->lines[0].length > 0 || (source->count > 1 && is_item(&source->lines[1]))) {
        return read_event_list(source);
    }
    return source->count > 1 ? read_event_mapping(source, branch) : WORKFLOW_UNREADABLE;
}

typedef enum scan_state { SCAN_OK, SCAN_REFUSED } scan_state;

static scan_state collect_region(const uint8_t *bytes, size_t length, size_t *position, const source_line *key_line,
                                 size_t value_offset, region *source) {
    source->lines[0] = *key_line;
    source->lines[0].text += value_offset;
    source->lines[0].length -= value_offset;
    source->lines[0].indent = 0;
    source->count = 1;
    for (;;) {
        size_t before = *position;
        source_line line;
        if (!next_line(bytes, length, position, &line)) {
            return SCAN_OK;
        }
        if (line.length == 0) {
            continue;
        }
        if (line.indent == 0 && !(source->lines[0].length == 0 && is_item(&line))) {
            *position = before;
            return SCAN_OK;
        }
        if (source->count == LINE_LIMIT) {
            return SCAN_REFUSED;
        }
        source->lines[source->count++] = line;
    }
}

static bool is_on_key(const source_line *line, size_t *value_offset) {
    word key;
    size_t after_colon;
    if (!read_key(line, &key, &after_colon) || !word_is(key, "on")) {
        return false;
    }
    *value_offset = skip_blanks(line, after_colon);
    return true;
}

static bool is_document_marker(const source_line *line, const char *marker) {
    return line->length >= 3 && memcmp(line->text, marker, 3) == 0 && (line->length == 3 || line->text[3] == ' ');
}

/** Finds the one top-level `on` key; a second document, a second `on` or none is refused. */
static scan_state find_on(const uint8_t *bytes, size_t length, region *source) {
    size_t position = length >= 3 && memcmp(bytes, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    bool content_seen = false;
    bool found = false;
    source_line line;
    while (next_line(bytes, length, &position, &line)) {
        size_t value_offset;
        if (line.length == 0 || line.indent != 0) {
            continue;
        }
        if (is_document_marker(&line, "...") || (is_document_marker(&line, "---") && content_seen)) {
            return SCAN_REFUSED;
        }
        if (is_document_marker(&line, "---")) {
            continue;
        }
        content_seen = true;
        if (!is_on_key(&line, &value_offset)) {
            continue;
        }
        if (found || collect_region(bytes, length, &position, &line, value_offset, source) != SCAN_OK) {
            return SCAN_REFUSED;
        }
        found = true;
    }
    return found ? SCAN_OK : SCAN_REFUSED;
}

workflow_start workflow_starts_on_push(const uint8_t *bytes, size_t length, const char *branch) {
    region source;
    if (bytes == NULL || branch == NULL || branch[0] == '\0' || memchr(bytes, '\0', length) != NULL ||
        find_on(bytes, length, &source) != SCAN_OK) {
        return WORKFLOW_UNREADABLE;
    }
    return read_on(&source, branch);
}
