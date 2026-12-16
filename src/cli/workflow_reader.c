#include "workflow_reader.h"

#include <string.h>

enum { LINE_LIMIT = 512 };

typedef struct source_line {
    const char *text;
    size_t length;
    size_t indent;
    bool irregular;
} source_line;

/** What follows the top-level `on` key: `lines[0]` is the rest of the key's own line, the others are its indented lines. */
typedef struct region {
    source_line lines[LINE_LIMIT];
    size_t count;
} region;

typedef enum scalar_mode { SCALAR_BLOCK, SCALAR_FLOW, SCALAR_KEY } scalar_mode;

static bool word_is(workflow_word value, const char *expected) {
    return value.length == strlen(expected) && memcmp(value.text, expected, value.length) == 0;
}

static bool is_blank(char letter) {
    return letter == ' ' || letter == '\t';
}

static bool opens_quote(const char *text, size_t index) {
    return (text[index] == '"' || text[index] == '\'') && (index == 0 || strchr(" [,{:-", text[index - 1]) != NULL);
}

/** Where the comment starts; `first_tab` is the first tab outside quotes before it, or `length`. */
static size_t scan_line(const char *text, size_t length, size_t *first_tab) {
    char quote = 0;
    *first_tab = length;
    for (size_t index = 0; index < length; index++) {
        char letter = text[index];
        if (quote != 0) {
            if (quote == '"' && letter == '\\') {
                index++;
            } else if (letter == quote) {
                quote = 0;
            }
        } else if (opens_quote(text, index)) {
            quote = letter;
        } else if (letter == '#' && (index == 0 || is_blank(text[index - 1]))) {
            return index;
        } else if (letter == '\t' && *first_tab == length) {
            *first_tab = index;
        }
    }
    return length;
}

/**
 * Reads the line at `*position` without its comment, its line end and its blanks at either end. False at the end. A line
 * with a tab outside quotes or a carriage return that does not end it is `irregular`: YAML separates by tabs where this
 * reader would not.
 */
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
    line->irregular = memchr(start, '\r', span) != NULL;
    while (offset < span && is_blank(start[offset])) {
        line->irregular = line->irregular || start[offset] == '\t';
        offset++;
    }
    line->indent = offset;
    size_t first_tab;
    size_t end = offset + scan_line(start + offset, span - offset, &first_tab);
    while (end > offset && is_blank(start[end - 1])) {
        end--;
    }
    line->irregular = line->irregular || offset + first_tab < end;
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

static bool equals_ignoring_case(const char *text, size_t length, const char *expected) {
    if (strlen(expected) != length) {
        return false;
    }
    for (size_t index = 0; index < length; index++) {
        char letter = text[index];
        if (letter >= 'A' && letter <= 'Z') {
            letter = (char)(letter - 'A' + 'a');
        }
        if (letter != expected[index]) {
            return false;
        }
    }
    return true;
}

static bool is_null_word(const char *text, size_t length) {
    return (length == 1 && text[0] == '~') || equals_ignoring_case(text, length, "null");
}

static bool is_digit(char letter) {
    return letter >= '0' && letter <= '9';
}

static bool is_digit_or_underscore(char letter) {
    return is_digit(letter) || letter == '_';
}

static size_t span_of(const char *text, size_t from, size_t length, bool (*accepts)(char)) {
    size_t end = from;
    while (end < length && accepts(text[end])) {
        end++;
    }
    return end - from;
}

static bool is_hex_digit(char letter) {
    return is_digit(letter) || (letter >= 'a' && letter <= 'f') || (letter >= 'A' && letter <= 'F');
}

static bool is_base_digit(char letter) {
    return is_hex_digit(letter) || letter == '_';
}

static bool is_sexagesimal_char(char letter) {
    return is_digit_or_underscore(letter) || letter == ':' || letter == '.';
}

static bool is_date_char(char letter) {
    return is_digit(letter) || strchr(":.TtZz+- ", letter) != NULL;
}

/** `0x1F`, `0b1`, `0o7`. */
static bool is_based_integer(const char *text, size_t length) {
    return length > 2 && text[0] == '0' && strchr("xXbBoO", text[1]) != NULL &&
           span_of(text, 2, length, is_base_digit) == length - 2;
}

/** A decimal integer or a float, with underscores, one point and an exponent; `1.x` and `1.2.3` are not. */
static bool is_decimal_number(const char *text, size_t length) {
    size_t at = span_of(text, 0, length, is_digit_or_underscore);
    size_t digits = at;
    if (at < length && text[at] == '.') {
        size_t fraction = span_of(text, at + 1, length, is_digit_or_underscore);
        digits += fraction;
        at += 1 + fraction;
    }
    if (digits == 0) {
        return false;
    }
    if (at < length && (text[at] == 'e' || text[at] == 'E')) {
        size_t exponent = at + 1 < length && (text[at + 1] == '+' || text[at + 1] == '-') ? at + 2 : at + 1;
        size_t exponent_digits = span_of(text, exponent, length, is_digit);
        at = exponent_digits > 0 ? exponent + exponent_digits : at;
    }
    return at == length;
}

static bool is_sexagesimal(const char *text, size_t length) {
    return is_digit(text[0]) && memchr(text, ':', length) != NULL &&
           span_of(text, 0, length, is_sexagesimal_char) == length;
}

/** `2001-12-14` and the timestamps that follow it. */
static bool is_date(const char *text, size_t length) {
    return length >= 8 && span_of(text, 0, length, is_digit) == 4 && text[4] == '-' &&
           span_of(text, 5, length, is_date_char) == length - 5 && is_digit(text[5]);
}

/** What YAML reads as a number: an integer, a float, a base 2, 8 or 16 integer, base 60, a date, `.inf` or `.nan`. */
static bool is_number_word(const char *text, size_t length) {
    size_t sign = text[0] == '+' || text[0] == '-' ? 1 : 0;
    const char *body = text + sign;
    size_t body_length = length - sign;
    if (body_length == 0) {
        return false;
    }
    return equals_ignoring_case(body, body_length, ".inf") || equals_ignoring_case(body, body_length, ".nan") ||
           is_based_integer(body, body_length) || is_decimal_number(body, body_length) ||
           is_sexagesimal(body, body_length) || (sign == 0 && is_date(body, body_length));
}

static bool is_boolean_word(const char *text, size_t length) {
    static const char *const words[] = {"true", "false", "yes", "no", "on", "off", "y", "n"};
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        if (equals_ignoring_case(text, length, words[index])) {
            return true;
        }
    }
    return false;
}

/** A plain word YAML would read as something other than a string; written quoted it is a string. */
static bool is_reserved_word(const char *text, size_t length) {
    return is_null_word(text, length) || is_boolean_word(text, length) || is_number_word(text, length);
}

static bool plain_may_start(const char *text, size_t length, scalar_mode mode) {
    char first = text[0];
    if (strchr("&*!|>%@`[{", first) != NULL || (mode == SCALAR_FLOW && strchr(",]}", first) != NULL)) {
        return false;
    }
    bool indicator = first == '-' || first == '?';
    return !indicator || (length > 1 && text[1] != ' ');
}

static bool read_quoted(const char *text, size_t length, size_t *offset, workflow_word *scalar) {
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

/** A quote mark or tab inside a plain word may have opened a quote the comment scan followed, which cannot be placed. */
static bool has_quote_or_tab(const char *text, size_t length) {
    for (size_t index = 0; index < length; index++) {
        if (text[index] == '\'' || text[index] == '"' || text[index] == '\t') {
            return true;
        }
    }
    return false;
}

static bool read_plain(const char *text, size_t length, size_t *offset, scalar_mode mode, workflow_word *scalar) {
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
    return end > start && !has_quote_or_tab(scalar->text, scalar->length) &&
           (mode == SCALAR_KEY || !is_reserved_word(scalar->text, scalar->length));
}

/** A quoted or plain word at `*offset`, left at the first character after it. Escapes, tags and anchors are refused. */
static bool read_scalar(const source_line *line, size_t *offset, scalar_mode mode, workflow_word *scalar) {
    if (*offset >= line->length) {
        return false;
    }
    char first = line->text[*offset];
    if (first == '"' || first == '\'') {
        return read_quoted(line->text, line->length, offset, scalar);
    }
    return read_plain(line->text, line->length, offset, mode, scalar);
}

static bool add_item(workflow_words *list, workflow_word item) {
    if (list->count == WORKFLOW_ITEM_LIMIT) {
        return false;
    }
    list->items[list->count++] = item;
    return true;
}

static bool read_block_item(const source_line *line, workflow_words *list) {
    size_t offset = skip_blanks(line, 1);
    workflow_word item;
    if (!read_scalar(line, &offset, SCALAR_BLOCK, &item) || skip_blanks(line, offset) != line->length) {
        return false;
    }
    return add_item(list, item);
}

/** The `-` items from line `first` on, deeper than `parent_indent` or at it; stops at the first line that is not one. */
static bool read_block_list(const region *source, size_t first, size_t parent_indent, workflow_words *list,
                            size_t *next) {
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

static bool read_flow_item(cursor *place, workflow_words *list) {
    const source_line *line = &place->source->lines[place->line];
    workflow_word item;
    if (!read_scalar(line, &place->offset, SCALAR_FLOW, &item)) {
        return false;
    }
    return add_item(list, item);
}

/** `[a, 'b', "c"]` over any number of lines; what follows the `]` on its line must be nothing. */
static bool read_flow_list(const region *source, size_t line_index, size_t offset, workflow_words *list,
                           size_t *next) {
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

static bool read_inline_scalar(const region *source, size_t line_index, size_t offset, workflow_words *list,
                               size_t *next) {
    const source_line *line = &source->lines[line_index];
    workflow_word item;
    if (!read_scalar(line, &offset, SCALAR_BLOCK, &item) || skip_blanks(line, offset) != line->length) {
        return false;
    }
    *next = line_index + 1;
    return add_item(list, item);
}

static bool read_key(const source_line *line, workflow_word *key, size_t *after_colon) {
    size_t offset = 0;
    if (!read_scalar(line, &offset, SCALAR_KEY, key)) {
        return false;
    }
    offset = skip_blanks(line, offset);
    if (offset >= line->length || line->text[offset] != ':') {
        return false;
    }
    *after_colon = offset + 1;
    return *after_colon == line->length || line->text[*after_colon] == ' ';
}

static bool is_key_line(const source_line *line) {
    workflow_word key;
    size_t after_colon;
    return read_key(line, &key, &after_colon);
}

/** A flow list or a word standing alone on the line `line_index`, which holds a value whose key is on the line above. */
static bool read_value_on_line(const region *source, size_t line_index, workflow_words *list, size_t *next) {
    if (source->lines[line_index].text[0] == '[') {
        return read_flow_list(source, line_index, 0, list, next);
    }
    return read_inline_scalar(source, line_index, 0, list, next);
}

static bool value_waits_on_next_line(const region *source, size_t line_index, size_t key_indent) {
    if (line_index + 1 >= source->count) {
        return false;
    }
    const source_line *below = &source->lines[line_index + 1];
    return below->indent > key_indent && !is_item(below) && (below->text[0] == '[' || !is_key_line(below));
}

/**
 * The value of the key whose line is `line_index` and whose value starts at `offset`: a word or a flow list, on the line
 * or the next, or a block list below it. `next` is the first line after it.
 */
static bool read_value_list(const region *source, size_t line_index, size_t offset, size_t key_indent,
                            workflow_words *list, size_t *next) {
    const source_line *line = &source->lines[line_index];
    if (list->present) {
        return false;
    }
    list->present = true;
    offset = skip_blanks(line, offset);
    if (offset == line->length && value_waits_on_next_line(source, line_index, key_indent)) {
        return read_value_on_line(source, line_index + 1, list, next);
    }
    if (offset == line->length) {
        return read_block_list(source, line_index + 1, key_indent, list, next);
    }
    if (line->text[offset] == '[') {
        return read_flow_list(source, line_index, offset, list, next);
    }
    return read_inline_scalar(source, line_index, offset, list, next);
}

static bool includes_word(const workflow_words *list, const char *expected) {
    for (size_t index = 0; index < list->count; index++) {
        if (word_is(list->items[index], expected)) {
            return true;
        }
    }
    return false;
}

static workflow_words *filter_named(workflow_push_filters *filters, workflow_word key) {
    static const char *const names[] = {"branches", "branches-ignore", "tags", "tags-ignore", "paths", "paths-ignore"};
    workflow_words *const lists[] = {&filters->branches, &filters->branches_ignore, &filters->tags,
                                     &filters->tags_ignore, &filters->paths, &filters->paths_ignore};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        if (word_is(key, names[index])) {
            return lists[index];
        }
    }
    return NULL;
}

/** The keys of `push` in lines `first` up to `end`, all at one indent deeper than `parent_indent`. */
static bool read_push_filters(const region *source, size_t first, size_t end, size_t parent_indent,
                              workflow_push_filters *filters) {
    size_t indent = source->lines[first].indent;
    size_t index = first;
    if (indent <= parent_indent) {
        return false;
    }
    while (index < end) {
        const source_line *line = &source->lines[index];
        workflow_word key;
        size_t offset;
        workflow_words *list = NULL;
        if (line->indent != indent || !read_key(line, &key, &offset) || (list = filter_named(filters, key)) == NULL ||
            !read_value_list(source, index, offset, indent, list, &index) || index > end) {
            return false;
        }
    }
    return true;
}

/** `push:` alone, or with a null or an empty flow mapping, all of which GitHub reads as every push. */
static bool push_value_is_empty(const source_line *line, size_t offset) {
    offset = skip_blanks(line, offset);
    const char *value = line->text + offset;
    size_t length = line->length - offset;
    return length == 0 || is_null_word(value, length) || (length == 2 && memcmp(value, "{}", 2) == 0);
}

static bool read_push(const region *source, size_t push_line, size_t end, size_t indent, size_t offset,
                      workflow_push_filters *filters) {
    const source_line *line = &source->lines[push_line];
    bool has_children = end > push_line + 1;
    if (!push_value_is_empty(line, offset)) {
        return false;
    }
    if (skip_blanks(line, offset) != line->length) {
        return !has_children;
    }
    return !has_children || read_push_filters(source, push_line + 1, end, indent, filters);
}

/** Finds the `push` key among the events; an item of another event sitting at the events' column is skipped. */
static bool find_push(const region *source, size_t indent, size_t *push_line, size_t *push_offset) {
    bool follows_push = false;
    *push_line = 0;
    for (size_t index = 1; index < source->count; index++) {
        const source_line *line = &source->lines[index];
        workflow_word key;
        size_t offset;
        if (line->indent < indent || (line->indent == indent && is_item(line) && follows_push)) {
            return false;
        }
        if (line->indent > indent || is_item(line)) {
            continue;
        }
        if (!read_key(line, &key, &offset) || word_is(key, "<<")) {
            return false;
        }
        follows_push = word_is(key, "push");
        if (follows_push && *push_line != 0) {
            return false;
        }
        if (follows_push) {
            *push_line = index;
            *push_offset = offset;
        }
    }
    return true;
}

static bool read_event_mapping(const region *source, workflow_events *events) {
    size_t indent = source->lines[1].indent;
    size_t push_line;
    size_t push_offset = 0;
    if (indent == 0 || !find_push(source, indent, &push_line, &push_offset)) {
        return false;
    }
    if (push_line == 0) {
        return true;
    }
    size_t end = push_line + 1;
    while (end < source->count && (source->lines[end].indent > indent)) {
        end++;
    }
    events->pushes = true;
    return read_push(source, push_line, end, indent, push_offset, &events->push);
}

static bool read_event_list(const region *source, size_t value_line, workflow_events *events) {
    workflow_words words;
    size_t next = 0;
    memset(&words, 0, sizeof words);
    bool read = source->lines[value_line].length > 0 && read_value_on_line(source, value_line, &words, &next);
    events->pushes = includes_word(&words, "push");
    return read && next == source->count;
}

static bool read_event_block_list(const region *source, workflow_events *events) {
    workflow_words words;
    size_t next = 0;
    memset(&words, 0, sizeof words);
    events->pushes = false;
    if (!read_block_list(source, 1, 0, &words, &next) || next != source->count) {
        return false;
    }
    events->pushes = includes_word(&words, "push");
    return true;
}

static bool read_on(const region *source, workflow_events *events) {
    for (size_t index = 0; index < source->count; index++) {
        if (source->lines[index].irregular) {
            return false;
        }
    }
    if (source->lines[0].length > 0) {
        return read_event_list(source, 0, events);
    }
    if (source->count == 1) {
        return false;
    }
    const source_line *first = &source->lines[1];
    if (is_item(first)) {
        return read_event_block_list(source, events);
    }
    if (first->text[0] == '[' || !is_key_line(first)) {
        return read_event_list(source, 1, events);
    }
    return read_event_mapping(source, events);
}

static bool is_document_marker(const source_line *line, const char *marker) {
    return line->length >= 3 && memcmp(line->text, marker, 3) == 0 && (line->length == 3 || line->text[3] == ' ');
}

static bool collect_region(const uint8_t *bytes, size_t length, size_t *position, const source_line *key_line,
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
            return true;
        }
        if (line.length == 0) {
            continue;
        }
        if (line.indent == 0 && !(source->lines[0].length == 0 && is_item(&line))) {
            *position = before;
            return is_key_line(&line) || is_document_marker(&line, "---") || is_document_marker(&line, "...");
        }
        if (source->count == LINE_LIMIT) {
            return false;
        }
        source->lines[source->count++] = line;
    }
}

static bool is_key_named(const source_line *line, const char *wanted, size_t *value_offset) {
    workflow_word key;
    size_t after_colon;
    if (!read_key(line, &key, &after_colon) || !word_is(key, wanted)) {
        return false;
    }
    *value_offset = skip_blanks(line, after_colon);
    return true;
}

/** Whether a line at column 0 may state a key this reader cannot name: an escaped one, a merge, a flow mapping. */
static bool may_hide_a_key(const source_line *line) {
    workflow_word key;
    size_t after_colon;
    return line->irregular || (!is_item(line) && (!read_key(line, &key, &after_colon) || word_is(key, "<<")));
}

typedef enum key_answer { KEY_ABSENT, KEY_FOUND, KEY_UNREADABLE } key_answer;

/**
 * Finds the one top-level key `wanted`; a second document or a second such key is refused. `hidden` says that a line
 * passed over may state a key that could not be read.
 */
static key_answer find_key(const uint8_t *bytes, size_t length, const char *wanted, region *source, bool *hidden) {
    size_t position = length >= 3 && memcmp(bytes, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    bool content_seen = false;
    key_answer answer = KEY_ABSENT;
    source_line line;
    *hidden = false;
    while (next_line(bytes, length, &position, &line)) {
        size_t value_offset;
        if (line.length == 0 || line.indent != 0) {
            continue;
        }
        if (is_document_marker(&line, "...") || (is_document_marker(&line, "---") && content_seen)) {
            return KEY_UNREADABLE;
        }
        if (is_document_marker(&line, "---")) {
            *hidden = *hidden || line.length > 3;
            continue;
        }
        content_seen = true;
        if (!is_key_named(&line, wanted, &value_offset)) {
            *hidden = *hidden || may_hide_a_key(&line);
            continue;
        }
        if (answer == KEY_FOUND || !collect_region(bytes, length, &position, &line, value_offset, source)) {
            return KEY_UNREADABLE;
        }
        answer = KEY_FOUND;
    }
    return answer;
}

bool workflow_read_events(const uint8_t *bytes, size_t length, workflow_events *events) {
    region source;
    bool hidden;
    memset(events, 0, sizeof *events);
    if (bytes == NULL || memchr(bytes, '\0', length) != NULL ||
        find_key(bytes, length, "on", &source, &hidden) != KEY_FOUND) {
        return false;
    }
    return read_on(&source, events);
}

workflow_name_answer workflow_read_name(const uint8_t *bytes, size_t length, workflow_word *name) {
    region source;
    bool hidden;
    workflow_words words;
    size_t next = 0;
    if (bytes == NULL || memchr(bytes, '\0', length) != NULL) {
        return WORKFLOW_NAME_UNREADABLE;
    }
    key_answer answer = find_key(bytes, length, "name", &source, &hidden);
    if (answer == KEY_UNREADABLE || hidden) {
        return WORKFLOW_NAME_UNREADABLE;
    }
    if (answer == KEY_ABSENT) {
        return WORKFLOW_NAME_ABSENT;
    }
    memset(&words, 0, sizeof words);
    if (source.count != 1 || source.lines[0].irregular || source.lines[0].length == 0 ||
        !read_inline_scalar(&source, 0, 0, &words, &next) || words.items[0].length == 0) {
        return WORKFLOW_NAME_UNREADABLE;
    }
    *name = words.items[0];
    return WORKFLOW_NAME_STATED;
}
