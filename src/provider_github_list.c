#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/memory.h"
#include "provider_github_internal.h"

#define PAGE_SIZE 100u
#define PAGE_LIMIT 100u

/** The `id` of every item read so far, in the order the host gave them. */
typedef struct read_items {
    uint64_t *numbers;
    size_t count;
    size_t capacity;
} read_items;

/** Reads one page into `items`, which is the caller's to delete. */
static naula_status read_page(const github_list *list, unsigned page, cJSON **items, naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    forge_reply reply;
    *items = NULL;
    snprintf(route, sizeof route, "%sper_page=%u&page=%u", list->route, PAGE_SIZE, page);
    naula_status status =
        naula_github_request(list->host, NULL, route, list->token, NULL, list->page_capacity, &reply, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    *items = naula_forge_parse_reply(naula_github_flavor(), &reply, &status, refusal);
    naula_forge_reply_release(&reply);
    if (status == NAULA_OK && !cJSON_IsArray(*items)) {
        status = naula_forge_refuse_malformed(naula_github_flavor(), refusal, "a page that is not a list");
    }
    return status;
}

static naula_status remember(read_items *read, const cJSON *item, naula_refusal *refusal) {
    if (read->count == read->capacity) {
        size_t capacity = read->capacity == 0 ? PAGE_SIZE : read->capacity * 2;
        uint64_t *grown = naula_memory_reallocate(read->numbers, capacity * sizeof *grown);
        if (grown == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        read->numbers = grown;
        read->capacity = capacity;
    }
    if (!naula_forge_read_exact_number(item, "id", &read->numbers[read->count])) {
        return naula_forge_refuse_malformed(naula_github_flavor(), refusal,
                                            "an item of a list with no number that can be read exactly");
    }
    read->count++;
    return NAULA_OK;
}

static naula_status take_page(const cJSON *items, read_items *read, github_take_item take, void *into,
                              naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        status = remember(read, item, refusal);
        if (status == NAULA_OK) {
            status = take(item, into, refusal);
        }
        if (status != NAULA_OK) {
            break;
        }
    }
    return status;
}

static int holds_page(const read_items *read, unsigned page, const cJSON *items) {
    size_t at = (size_t)(page - 1) * PAGE_SIZE;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        uint64_t number = 0;
        if (at >= read->count || !naula_forge_read_exact_number(item, "id", &number) || number != read->numbers[at++]) {
            return 0;
        }
    }
    return at == (size_t)page * PAGE_SIZE;
}

/**
 * Reads every full page before `last` again. Pages are counted by place, so an item deleted, made or renamed while they are
 * read can move another onto a page already read, and the list would lack it without a word.
 */
static naula_status check_unchanged(const github_list *list, unsigned last, const read_items *read,
                                    naula_refusal *refusal) {
    for (unsigned page = 1; page < last; page++) {
        cJSON *items = NULL;
        naula_status status = read_page(list, page, &items, refusal);
        int same = status == NAULA_OK && holds_page(read, page, items);
        cJSON_Delete(items);
        if (status != NAULA_OK) {
            return status;
        }
        if (!same) {
            naula_refuse(refusal, "listing_changed", "run again", "the %s of %s changed while they were listed",
                         list->what, list->owner);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static naula_status read_pages(const github_list *list, read_items *read, github_take_item take, void *into,
                               naula_refusal *refusal) {
    char code[64];
    for (unsigned page = 1; page <= PAGE_LIMIT; page++) {
        cJSON *items = NULL;
        size_t before = read->count;
        naula_status status = read_page(list, page, &items, refusal);
        if (status == NAULA_OK) {
            status = take_page(items, read, take, into, refusal);
        }
        cJSON_Delete(items);
        if (status != NAULA_OK) {
            return status;
        }
        if (read->count - before < PAGE_SIZE) {
            return check_unchanged(list, page, read, refusal);
        }
    }
    snprintf(code, sizeof code, "too_many_%s", list->what);
    naula_refuse(refusal, code, "list a smaller account", "the %s of %s are more than are listed", list->what, list->owner);
    return NAULA_REFUSED;
}

naula_status naula_github_read_list(const github_list *list, github_take_item take, void *into,
                                    naula_refusal *refusal) {
    read_items read = {NULL, 0, 0};
    naula_status status = read_pages(list, &read, take, into, refusal);
    naula_memory_release(read.numbers);
    return status;
}
