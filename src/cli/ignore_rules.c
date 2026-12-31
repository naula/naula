#include "ignore_rules.h"

#include <string.h>

#include "naula/memory.h"

static size_t count_lines(const char *text, size_t length) {
    size_t lines = 1;
    for (size_t index = 0; index < length; index++) {
        lines += text[index] == '\n';
    }
    return lines;
}

/** The length of the line without the spaces at its end, but with one a `\` stands before. */
static size_t trimmed(const char *line, size_t length) {
    size_t kept = 0;
    for (size_t index = 0; index < length; index++) {
        if (line[index] == '\\') {
            index++;
            kept = index < length ? index + 1 : length;
        } else if (line[index] != ' ') {
            kept = index + 1;
        }
    }
    return kept;
}

/**
 * How many characters stand before the first special one where stars follow them. Git before 2.54 compares those first and
 * takes the stars for the start of a pattern of its own, so for folders.
 */
static size_t find_cut(const char *text, size_t length) {
    size_t plain = 0;
    while (plain < length && strchr("*?[\\", text[plain]) == NULL) {
        plain++;
    }
    return length - plain >= 2 && memcmp(text + plain, "**", 2) == 0 ? plain : 0;
}

static naula_status read_patterns(const char *text, size_t length, ignore_rule *rule) {
    size_t cut = rule->is_for_names ? 0 : find_cut(text, length);
    naula_status status = ignore_pattern_read(text, length, 0, &rule->pattern);
    if (status == NAULA_OK && cut > 0) {
        status = ignore_pattern_read(text, length, cut, &rule->older);
    }
    return status;
}

/** Reads one line; one that holds no rule leaves the pattern empty. */
static naula_status read_rule(const char *line, size_t length, ignore_rule *rule) {
    memset(rule, 0, sizeof *rule);
    if (length == 0 || line[0] == '#') {
        return NAULA_OK;
    }
    length = trimmed(line, length);
    rule->is_kept = length > 0 && line[0] == '!';
    line += rule->is_kept;
    length -= (size_t)rule->is_kept;
    rule->is_for_folders = length > 0 && line[length - 1] == '/';
    length -= (size_t)rule->is_for_folders;
    rule->is_for_names = length > 0 && memchr(line, '/', length) == NULL;
    int is_from_the_folder = length > 0 && line[0] == '/';
    return read_patterns(line + is_from_the_folder, length - (size_t)is_from_the_folder, rule);
}

static naula_status make_room_for_states(ignore_rules *rules, size_t token_count) {
    size_t needed = 2 * (token_count + 1);
    if (needed <= rules->state_capacity) {
        return NAULA_OK;
    }
    uint8_t *states = naula_memory_reallocate(rules->states, needed);
    if (states == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    rules->states = states;
    rules->state_capacity = needed;
    return NAULA_OK;
}

/** The length of the line as git reads it: up to a NUL, and without the return Windows ends it with. */
static size_t line_length_of(const char *line, size_t length) {
    const char *stop = memchr(line, '\0', length);
    if (stop != NULL) {
        return (size_t)(stop - line);
    }
    return length - (length > 0 && line[length - 1] == '\r');
}

static naula_status read_rules(ignore_rules *rules, ignore_list *list, const char *text, size_t length) {
    static const char byte_order_mark[] = "\xEF\xBB\xBF";
    const char *end = text + length;
    if (length >= 3 && memcmp(text, byte_order_mark, 3) == 0) {
        text += 3;
    }
    naula_status status = NAULA_OK;
    while (status == NAULA_OK && text < end) {
        const char *line_end = memchr(text, '\n', (size_t)(end - text));
        const char *next = line_end == NULL ? end : line_end + 1;
        size_t line_length = line_length_of(text, (size_t)((line_end == NULL ? end : line_end) - text));
        ignore_rule *rule = &list->rules[list->count++];
        status = read_rule(text, line_length, rule);
        if (status == NAULA_OK) {
            size_t older = rule->older.count;
            status = make_room_for_states(rules, older > rule->pattern.count ? older : rule->pattern.count);
        }
        text = next;
    }
    return status;
}

static ignore_list *append_list(ignore_rules *rules) {
    if (rules->count == rules->capacity) {
        size_t capacity = rules->capacity == 0 ? 8 : rules->capacity * 2;
        ignore_list *lists = naula_memory_reallocate(rules->lists, capacity * sizeof *lists);
        if (lists == NULL) {
            return NULL;
        }
        rules->lists = lists;
        rules->capacity = capacity;
    }
    ignore_list *list = &rules->lists[rules->count++];
    memset(list, 0, sizeof *list);
    return list;
}

naula_status ignore_rules_add(ignore_rules *rules, const char *folder, const char *text, size_t length, size_t outer,
                              size_t *added) {
    ignore_list *list = append_list(rules);
    if (list == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    list->outer = outer;
    list->folder = naula_memory_duplicate_text(folder);
    list->rules = naula_memory_allocate(count_lines(text, length) * sizeof *list->rules);
    if (list->folder == NULL || list->rules == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *added = rules->count - 1;
    return read_rules(rules, list, text, length);
}

size_t ignore_rules_list_of(const ignore_rules *rules, const char *folder, size_t outer) {
    for (size_t index = rules->count; index > 0; index--) {
        if (strcmp(rules->lists[index - 1].folder, folder) == 0) {
            return index - 1;
        }
    }
    return outer;
}

static int stands_for(const ignore_rules *rules, const ignore_rule *rule, const char *below, const char *name,
                      int is_folder) {
    if (rule->is_for_folders && !is_folder) {
        return 0;
    }
    const char *text = rule->is_for_names ? name : below;
    int stands = ignore_pattern_matches(&rule->pattern, text, rules->ignores_case, rules->states);
    if (rule->older.count == 0 || stands == rule->is_kept) {
        return stands;
    }
    return ignore_pattern_matches(&rule->older, text, rules->ignores_case, rules->states);
}

int ignore_rules_ignore(const ignore_rules *rules, size_t list, const char *path, int is_folder) {
    const char *slash = strrchr(path, '/');
    const char *name = slash == NULL ? path : slash + 1;
    for (; list != IGNORE_NO_LIST; list = rules->lists[list].outer) {
        const ignore_list *asked = &rules->lists[list];
        const char *below = path + strlen(asked->folder);
        for (size_t index = asked->count; index > 0; index--) {
            if (stands_for(rules, &asked->rules[index - 1], below, name, is_folder)) {
                return !asked->rules[index - 1].is_kept;
            }
        }
    }
    return 0;
}

void ignore_rules_release(ignore_rules *rules) {
    for (size_t index = 0; index < rules->count; index++) {
        ignore_list *list = &rules->lists[index];
        for (size_t rule = 0; rule < list->count; rule++) {
            ignore_pattern_release(&list->rules[rule].pattern);
            ignore_pattern_release(&list->rules[rule].older);
        }
        naula_memory_release(list->rules);
        naula_memory_release(list->folder);
    }
    naula_memory_release(rules->lists);
    naula_memory_release(rules->states);
    memset(rules, 0, sizeof *rules);
}
