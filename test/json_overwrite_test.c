/**
 * @file
 * What naula_json_parse frees holds nothing of the text it read, which may be an answer with a secret in it. The
 * binary's allocator is this file's own: it looks into every block as it is released.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "naula/json.h"
#include "naula/memory.h"

#define SECRET "a-secret"

/** What stands before each block, as wide as any alignment needs. */
typedef union block_head {
    size_t length;
    long double widest;
    void *pointer;
} block_head;

static int freed_with_secret;
static int allocations_left = -1;

static int holds_secret(const char *bytes, size_t length) {
    size_t width = strlen(SECRET);
    for (size_t at = 0; at + width <= length; at++) {
        if (memcmp(bytes + at, SECRET, width) == 0) {
            return 1;
        }
    }
    return 0;
}

void *naula_memory_allocate(size_t bytes) {
    if (allocations_left == 0) {
        return NULL;
    }
    allocations_left -= allocations_left > 0;
    block_head *head = calloc(1, sizeof *head + bytes);
    if (head == NULL) {
        return NULL;
    }
    head->length = bytes;
    return head + 1;
}

void naula_memory_release(void *block) {
    if (block != NULL) {
        block_head *head = (block_head *)block - 1;
        freed_with_secret += holds_secret(block, head->length);
        free(head);
    }
}

void *naula_memory_reallocate(void *block, size_t bytes) {
    void *grown = naula_memory_allocate(bytes);
    if (grown != NULL && block != NULL) {
        size_t length = ((block_head *)block - 1)->length;
        memcpy(grown, block, length < bytes ? length : bytes);
        naula_memory_release(block);
    }
    return grown;
}

char *naula_memory_duplicate_text(const char *text) {
    char *copy = naula_memory_allocate(strlen(text) + 1);
    if (copy != NULL) {
        strcpy(copy, text);
    }
    return copy;
}

/** How many blocks with the secret a parse of `text` frees by itself; what it answers is the caller's to free. */
static int freed_by_parsing(const char *text, naula_status expected) {
    cJSON *root = NULL;
    const char *reason = NULL;
    freed_with_secret = 0;
    CHECK(naula_json_parse_keeping_last_value((const uint8_t *)text, strlen(text), &root, &reason) == expected);
    int freed = freed_with_secret;
    cJSON_Delete(root);
    return freed;
}

static void the_copy_that_was_parsed_is_overwritten(void) {
    CHECK(freed_by_parsing("{\"token\":\"" SECRET "\"}", NAULA_OK) == 0);
    CHECK(freed_by_parsing("\"" SECRET "\"", NAULA_OK) == 0);
    CHECK(freed_by_parsing("{\"token\":\"" SECRET "\",\"other\":\"\\u0000\"}", NAULA_MALFORMED) == 0);
}

static void a_member_dropped_for_a_later_one_is_overwritten(void) {
    CHECK(freed_by_parsing("{\"token\":\"" SECRET "\",\"token\":\"b\",\"token\":\"c\"}", NAULA_OK) == 0);
    CHECK(freed_by_parsing("{\"token\":\"a\",\"token\":\"" SECRET "\",\"token\":\"c\"}", NAULA_OK) == 0);
    CHECK(freed_by_parsing("{\"a\":{\"b\":[1,\"" SECRET "\"]},\"a\":1}", NAULA_OK) == 0);
}

static void a_dropped_member_s_name_is_overwritten(void) {
    CHECK(freed_by_parsing("{\"" SECRET "\":1,\"" SECRET "\":2}", NAULA_OK) == 0);
    CHECK(freed_by_parsing("{\"a\":{\"" SECRET "\":1},\"a\":2}", NAULA_OK) == 0);
}

static void the_copy_is_overwritten_when_memory_runs_out(void) {
    allocations_left = 1;
    CHECK(freed_by_parsing("\"" SECRET "\"", NAULA_OUT_OF_MEMORY) == 0);
    allocations_left = -1;
}

static void what_is_answered_is_left_whole(void) {
    static const char TEXT[] = "{\"a\":1,\"b\":\"x\",\"a\":{\"c\":\"" SECRET "\"}}";
    cJSON *root = NULL;
    const char *reason = NULL;
    CHECK(naula_json_parse_keeping_last_value((const uint8_t *)TEXT, strlen(TEXT), &root, &reason) == NAULA_OK);
    char *written = cJSON_PrintUnformatted(root);
    check_text(written, "{\"a\":{\"c\":\"" SECRET "\"},\"b\":\"x\"}", "the tree");
    cJSON_free(written);
    cJSON_Delete(root);
}

int main(void) {
    naula_json_use_allocator();
    the_copy_that_was_parsed_is_overwritten();
    a_member_dropped_for_a_later_one_is_overwritten();
    a_dropped_member_s_name_is_overwritten();
    the_copy_is_overwritten_when_memory_runs_out();
    what_is_answered_is_left_whole();
    return check_summary("json_overwrite_test");
}
