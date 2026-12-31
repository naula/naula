#include "repo_file_edit.h"

#include <stdlib.h>
#include <string.h>

#include "naula/memory.h"
#include "repo_file_references.h"

/** Text to put in place of the bytes from `start` to `end`, which are none where it is only added. */
typedef struct splice {
    const char *start;
    const char *end;
    char *text;
} splice;

typedef struct splices {
    splice *items;
    size_t count;
} splices;

/** @implNote The walk below reads text naula_repo_file_parse took, so it is JSON and nothing here checks that again. */
static const char *skip_space(const char *at) {
    return at + strspn(at, " \t\r\n");
}

static const char *skip_string(const char *at) {
    for (at++; *at != '"'; at++) {
        at += *at == '\\';
    }
    return at + 1;
}

static const char *skip_value(const char *at) {
    size_t depth = 0;
    if (*at != '{' && *at != '[') {
        return *at == '"' ? skip_string(at) : at + strcspn(at, " \t\r\n,]}");
    }
    do {
        depth += *at == '{' || *at == '[';
        depth -= *at == '}' || *at == ']';
        at = *at == '"' ? skip_string(at) : at + 1;
    } while (depth > 0);
    return at;
}

/** The first member or element after `at`, the bracket or comma before it; NULL where the container ends. */
static const char *next_item(const char *at) {
    at = skip_space(at + 1);
    return *at == '}' || *at == ']' ? NULL : at;
}

static const char *item_after(const char *value) {
    const char *end = skip_space(skip_value(value));
    return *end == ',' ? next_item(end) : NULL;
}

/** The value of the member `name` of the object at `object`, NULL for none, as for a name spelled with an escape. */
static const char *find_member(const char *object, const char *name) {
    size_t length = strlen(name);
    for (const char *key = next_item(object); key != NULL;) {
        const char *key_end = skip_string(key);
        const char *value = skip_space(skip_space(key_end) + 1);
        if ((size_t)(key_end - key) == length + 2 && strncmp(key + 1, name, length) == 0) {
            return value;
        }
        key = item_after(value);
    }
    return NULL;
}

static naula_status refuse_unwritable(naula_refusal *refusal) {
    naula_refuse(refusal, "repo-file-unwritable", "move the pins there by hand, with naula update",
                 "the pins cannot be moved in repo.json without changing more of it");
    return NAULA_REFUSED;
}

/** Takes `text` over. */
static naula_status add_splice(splices *made, const char *start, const char *end, char *text) {
    splice *grown = text == NULL ? NULL : naula_memory_reallocate(made->items, (made->count + 1) * sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(text);
        return NAULA_OUT_OF_MEMORY;
    }
    made->items = grown;
    grown[made->count++] = (splice){start, end, text};
    return NAULA_OK;
}

static void release_splices(splices *made) {
    for (size_t index = 0; index < made->count; index++) {
        naula_memory_release(made->items[index].text);
    }
    naula_memory_release(made->items);
}

/** `text` with `more` at its end, releasing it; NULL when memory ran out, also before. */
static char *extend(char *text, const char *more, size_t length) {
    size_t held = text == NULL ? 0 : strlen(text);
    char *longer = text == NULL ? NULL : naula_memory_reallocate(text, held + length + 1);
    if (longer == NULL) {
        naula_memory_release(text);
        return NULL;
    }
    memcpy(longer + held, more, length);
    longer[held + length] = '\0';
    return longer;
}

static char *add_place(char *text, const char *separator, size_t separator_length, const naula_place *place) {
    char *line = repo_file_place_line(place);
    if (line == NULL) {
        naula_memory_release(text);
        return NULL;
    }
    text = extend(text, separator, separator_length);
    text = extend(text, line, strlen(line));
    naula_memory_release(line);
    return text;
}

/** Writes anew each place at `list` that `wanted` says more of, as a number beside the address written there. */
static naula_status edit_homes(splices *made, const char *list, const naula_reference *written,
                               const naula_reference *wanted) {
    const char *item = next_item(list);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && item != NULL && index < written->at_count; index++) {
        if (written->at[index].kind != wanted->at[index].kind) {
            status = add_splice(made, item, skip_value(item), repo_file_place_line(&wanted->at[index]));
        }
        item = item_after(item);
    }
    return status;
}

/** Adds the homes `wanted` holds beyond the `written` ones after the last of the list at `list`. */
static naula_status add_homes(splices *made, const char *list, const naula_reference *wanted, size_t written) {
    const char *last = next_item(list);
    const char *before = NULL;
    for (const char *next = last == NULL ? NULL : item_after(last); next != NULL; next = item_after(last)) {
        before = last;
        last = next;
    }
    if (last == NULL) {
        return NAULA_REFUSED;
    }
    const char *gap = before == NULL ? list + 1 : skip_value(before);
    size_t gap_length = (size_t)(last - gap);
    int is_one_to_a_line = before == NULL && memchr(gap, '\n', gap_length) != NULL;
    char *text = naula_memory_duplicate_text("");
    for (size_t index = written; text != NULL && index < wanted->at_count; index++) {
        if (before == NULL) {
            text = extend(text, is_one_to_a_line ? "," : ", ", is_one_to_a_line ? 1 : 2);
        }
        text = add_place(text, gap, before == NULL && !is_one_to_a_line ? 0 : gap_length, &wanted->at[index]);
    }
    const char *end = skip_value(last);
    return add_splice(made, end, end, text);
}

static char *quote(const char *commit) {
    char *text = extend(naula_memory_duplicate_text("\""), commit, strlen(commit));
    return extend(text, "\"", 1);
}

static naula_status edit_entry(splices *made, const char *entry, const naula_dependency *written,
                               const naula_dependency *wanted) {
    naula_status status = NAULA_OK;
    if (strcmp(written->commit, wanted->commit) != 0) {
        const char *commit = find_member(entry, "commit");
        status = commit == NULL ? NAULA_REFUSED : add_splice(made, commit, skip_value(commit), quote(wanted->commit));
    }
    const char *list = find_member(entry, "at");
    if (status != NAULA_OK || list == NULL || wanted->reference.at_count < written->reference.at_count) {
        return status;
    }
    status = edit_homes(made, list, &written->reference, &wanted->reference);
    if (status == NAULA_OK && wanted->reference.at_count > written->reference.at_count) {
        status = add_homes(made, list, &wanted->reference, written->reference.at_count);
    }
    return status;
}

static naula_status edit_entries(splices *made, const char *text, const naula_repo_file *written,
                                 const naula_repo_file *wanted) {
    const char *list = find_member(skip_space(text), "dependencies");
    const char *entry = list == NULL ? NULL : next_item(list);
    naula_status status = written->dependency_count == wanted->dependency_count ? NAULA_OK : NAULA_REFUSED;
    for (size_t index = 0; status == NAULA_OK && index < written->dependency_count; index++) {
        status = entry == NULL ? NAULA_REFUSED
                               : edit_entry(made, entry, &written->dependencies[index], &wanted->dependencies[index]);
        entry = entry == NULL ? NULL : item_after(entry);
    }
    return status;
}

static int by_place(const void *left, const void *right) {
    const splice *one = left;
    const splice *other = right;
    return (one->start > other->start) - (one->start < other->start);
}

static naula_status put_together(const char *text, size_t length, splices *made, char **edited, size_t *edited_length) {
    size_t total = length;
    if (made->count > 0) {
        qsort(made->items, made->count, sizeof *made->items, by_place);
    }
    for (size_t index = 0; index < made->count; index++) {
        total += strlen(made->items[index].text);
    }
    char *out = naula_memory_allocate(total + 1);
    if (out == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t used = 0;
    const char *from = text;
    for (size_t index = 0; index < made->count; index++) {
        const splice *each = &made->items[index];
        size_t kept = (size_t)(each->start - from);
        size_t added = strlen(each->text);
        memcpy(out + used, from, kept);
        memcpy(out + used + kept, each->text, added);
        used += kept + added;
        from = each->end;
    }
    size_t rest = length - (size_t)(from - text);
    memcpy(out + used, from, rest);
    out[used + rest] = '\0';
    *edited = out;
    *edited_length = used + rest;
    return NAULA_OK;
}

/** Refuses an edit that says anything but what `wanted` does, both written the one way the format has. */
static naula_status refuse_other_meaning(const char *edited, size_t length, const naula_repo_file *wanted,
                                         naula_refusal *refusal) {
    naula_repo_file file;
    char *said = NULL;
    char *meant = NULL;
    size_t said_length = 0;
    size_t meant_length = 0;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    naula_status status = naula_repo_file_parse((const uint8_t *)edited, length, &file, refusal);
    if (status == NAULA_OK) {
        status = naula_repo_file_write(&file, &said, &said_length);
    }
    if (status == NAULA_OK) {
        status = naula_repo_file_write(wanted, &meant, &meant_length);
    }
    int is_same = status == NAULA_OK && said_length == meant_length && memcmp(said, meant, said_length) == 0;
    naula_memory_release(said);
    naula_memory_release(meant);
    naula_repo_file_release(&file);
    return status == NAULA_OUT_OF_MEMORY || is_same ? status : refuse_unwritable(refusal);
}

naula_status repo_file_move_pins(const uint8_t *bytes, size_t length, const naula_repo_file *wanted, char **edited,
                                 size_t *edited_length, naula_refusal *refusal) {
    splices made = {NULL, 0};
    naula_repo_file written;
    memset(&written, 0, sizeof written);
    written.size = sizeof written;
    *edited = NULL;
    *edited_length = 0;
    char *text = naula_memory_allocate(length + 1);
    if (text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(text, bytes, length);
    text[length] = '\0';
    char place[REPO_FILE_PLACE_NAME_SIZE];
    naula_status status = repo_file_find_no_address(wanted, place, sizeof place)
                              ? refuse_unwritable(refusal)
                              : naula_repo_file_parse(bytes, length, &written, refusal);
    if (status == NAULA_OK) {
        status = edit_entries(&made, text, &written, wanted);
        status = status == NAULA_REFUSED ? refuse_unwritable(refusal) : status;
    }
    if (status == NAULA_OK) {
        status = put_together(text, length, &made, edited, edited_length);
    }
    if (status == NAULA_OK) {
        status = refuse_other_meaning(*edited, *edited_length, wanted, refusal);
    }
    if (status != NAULA_OK) {
        naula_memory_release(*edited);
        *edited = NULL;
        *edited_length = 0;
    }
    release_splices(&made);
    naula_memory_release(text);
    naula_repo_file_release(&written);
    return status;
}
