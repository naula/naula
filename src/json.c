#include <string.h>

#include "naula/json.h"
#include "naula/memory.h"

#define NOT_AN_ESCAPED_UNIT (-1L)
#define ESCAPE_WIDTH 6

void naula_json_use_allocator(void) {
    cJSON_Hooks hooks = {naula_memory_allocate, naula_memory_release};
    cJSON_InitHooks(&hooks);
}

static int hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

static long escaped_unit_at(const char *text, size_t length, size_t at) {
    if (at + ESCAPE_WIDTH > length || text[at] != '\\' || text[at + 1] != 'u') {
        return NOT_AN_ESCAPED_UNIT;
    }
    long unit = 0;
    for (size_t offset = 2; offset < ESCAPE_WIDTH; offset++) {
        int digit = hex_value(text[at + offset]);
        if (digit < 0) {
            return NOT_AN_ESCAPED_UNIT;
        }
        unit = unit * 16 + digit;
    }
    return unit;
}

static int is_high_surrogate(long unit) {
    return unit >= 0xD800 && unit <= 0xDBFF;
}

static int is_low_surrogate(long unit) {
    return unit >= 0xDC00 && unit <= 0xDFFF;
}

/**
 * How many bytes past the backslash the escape at `at` covers, rewriting an unpaired surrogate to U+FFFD in place,
 * since cJSON refuses one and that refusal would read as running out of memory.
 */
static size_t rewrite_escape(char *text, size_t length, size_t at, int *carries_nul) {
    long unit = escaped_unit_at(text, length, at);
    if (unit == NOT_AN_ESCAPED_UNIT) {
        return 1;
    }
    if (unit == 0) {
        *carries_nul = 1;
        return 0;
    }
    if (is_high_surrogate(unit) && is_low_surrogate(escaped_unit_at(text, length, at + ESCAPE_WIDTH))) {
        return 2 * ESCAPE_WIDTH - 1;
    }
    if (is_high_surrogate(unit) || is_low_surrogate(unit)) {
        memcpy(text + at, "\\uFFFD", ESCAPE_WIDTH);
    }
    return ESCAPE_WIDTH - 1;
}

static int rewrite_escapes(char *text, size_t length) {
    int carries_nul = 0;
    int in_string = 0;
    for (size_t index = 0; index < length && !carries_nul; index++) {
        if (text[index] == '"') {
            in_string = !in_string;
        } else if (in_string && text[index] == '\\') {
            index += rewrite_escape(text, length, index, &carries_nul);
        }
    }
    return !carries_nul;
}

/** Frees the copy, which may be an answer with a secret in it. */
static void release_copy(char *text, size_t length) {
    naula_overwrite(text, length);
    naula_memory_release(text);
}

static const char *refusal_of(const uint8_t *bytes, size_t length) {
    if (!naula_json_is_valid_utf8(bytes, length)) {
        return "is not UTF-8";
    }
    if (!naula_json_is_grammar((const char *)bytes, length)) {
        return "is not JSON";
    }
    return NULL;
}

naula_status naula_json_parse(const uint8_t *bytes, size_t length, cJSON **root, const char **reason) {
    *root = NULL;
    *reason = length == 0 ? "is empty" : refusal_of(bytes, length);
    if (*reason != NULL) {
        return NAULA_MALFORMED;
    }
    char *text = naula_memory_allocate(length + 1);
    if (text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(text, bytes, length);
    text[length] = '\0';
    if (!rewrite_escapes(text, length)) {
        release_copy(text, length);
        *reason = "carries an escaped NUL";
        return NAULA_MALFORMED;
    }
    *root = cJSON_ParseWithLength(text, length);
    release_copy(text, length);
    return *root == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static void overwrite_text(char *text) {
    if (text != NULL) {
        naula_overwrite(text, strlen(text));
    }
}

/** Overwrites every text and name of an item about to be dropped, which the reader of the tree never sees. */
static void overwrite_item(cJSON *item) {
    overwrite_text(item->valuestring);
    overwrite_text(item->string);
    for (cJSON *child = item->child; child != NULL; child = child->next) {
        overwrite_item(child);
    }
}

static void drop_item(cJSON *item) {
    if (item != NULL) {
        overwrite_item(item);
        cJSON_Delete(item);
    }
}

static cJSON *detach_later_duplicates(cJSON *object, const cJSON *member) {
    cJSON *last = NULL;
    cJSON *later = member->next;
    while (later != NULL) {
        cJSON *next = later->next;
        if (later->string != NULL && strcmp(later->string, member->string) == 0) {
            drop_item(last);
            last = cJSON_DetachItemViaPointer(object, later);
        }
        later = next;
    }
    return last;
}

static void keep_last_of_each_key(cJSON *item) {
    cJSON *child = item->child;
    while (child != NULL) {
        if (cJSON_IsObject(item) && child->string != NULL) {
            cJSON *last = detach_later_duplicates(item, child);
            if (last != NULL) {
                overwrite_item(child);
                cJSON_ReplaceItemViaPointer(item, child, last);
                child = last;
            }
        }
        keep_last_of_each_key(child);
        child = child->next;
    }
}

naula_status naula_json_parse_keeping_last_value(const uint8_t *bytes, size_t length, cJSON **root,
                                                 const char **reason) {
    naula_status status = naula_json_parse(bytes, length, root, reason);
    if (status == NAULA_OK) {
        keep_last_of_each_key(*root);
    }
    return status;
}
