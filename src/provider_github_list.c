#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/memory.h"
#include "provider_github_internal.h"

#define PAGE_SIZE 100u
#define PAGE_LIMIT 100u

/** What tells an item of a list from another, and whether it is still open to the same readers. */
typedef struct read_item {
    uint64_t number;
    naula_visibility visibility;
} read_item;

/** Reads one page into `items`, which is the caller's to delete. `has_next` is whether the host names a page after it. */
static naula_status read_page(const github_list *list, unsigned page, cJSON **items, int *has_next,
                              naula_refusal *refusal) {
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
    *has_next = reply.has_next;
    naula_forge_reply_release(&reply);
    if (status == NAULA_OK && !cJSON_IsArray(*items)) {
        status = naula_forge_refuse_malformed(naula_github_flavor(), refusal, "a page that is not a list");
    }
    return status;
}

static naula_status remember(forge_growing_list *read, const cJSON *item, naula_refusal *refusal) {
    read_item *next = naula_forge_next_item(read);
    if (next == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    next->visibility = naula_github_visibility_of(item);
    return naula_forge_read_exact_number(item, "id", &next->number)
               ? NAULA_OK
               : naula_forge_refuse_malformed(naula_github_flavor(), refusal,
                                              "an item of a list with no number that can be read exactly");
}

static naula_status take_page(const cJSON *items, forge_growing_list *read, github_take_item take, void *into,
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

/** Whether `items` are those read from place `at` on, which is moved behind them. */
static int holds_page(const forge_growing_list *read, const cJSON *items, size_t *at) {
    const read_item *held = read->items;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        uint64_t number = 0;
        if (*at >= read->count || !naula_forge_read_exact_number(item, "id", &number) || number != held[*at].number ||
            naula_github_visibility_of(item) != held[*at].visibility) {
            return 0;
        }
        (*at)++;
    }
    return 1;
}

static naula_status refuse_changed(const github_list *list, naula_refusal *refusal) {
    naula_refuse(refusal, "listing_changed", "run again", "the %s of %s changed while they were listed", list->what,
                 list->owner);
    return NAULA_REFUSED;
}

/**
 * Reads every page before `last`, whose items begin at `last_start`, again. Pages are counted by place, so an item deleted,
 * made or renamed while they are read can move another onto a page already read, and the list would lack it without a word.
 */
static naula_status check_unchanged(const github_list *list, unsigned last, size_t last_start,
                                    const forge_growing_list *read, naula_refusal *refusal) {
    size_t at = 0;
    for (unsigned page = 1; page < last; page++) {
        cJSON *items = NULL;
        int has_next = 0;
        naula_status status = read_page(list, page, &items, &has_next, refusal);
        int is_same = status == NAULA_OK && holds_page(read, items, &at);
        cJSON_Delete(items);
        if (status != NAULA_OK) {
            return status;
        }
        if (!is_same) {
            return refuse_changed(list, refusal);
        }
    }
    return at == last_start ? NAULA_OK : refuse_changed(list, refusal);
}

/** @implNote A host may send a page that is not full before the last, and a full one without saying that another follows. */
static naula_status read_pages(const github_list *list, forge_growing_list *read, github_take_item take, void *into,
                               naula_refusal *refusal) {
    char code[64];
    for (unsigned page = 1; page <= PAGE_LIMIT; page++) {
        cJSON *items = NULL;
        int has_next = 0;
        size_t start = read->count;
        naula_status status = read_page(list, page, &items, &has_next, refusal);
        if (status == NAULA_OK) {
            status = take_page(items, read, take, into, refusal);
        }
        cJSON_Delete(items);
        if (status != NAULA_OK) {
            return status;
        }
        if (!has_next && read->count - start < PAGE_SIZE) {
            return check_unchanged(list, page, start, read, refusal);
        }
    }
    snprintf(code, sizeof code, "too_many_%s", list->what);
    naula_refuse(refusal, code, "list a smaller account", "the %s of %s are more than are listed", list->what, list->owner);
    return NAULA_REFUSED;
}

naula_status naula_github_read_list(const github_list *list, github_take_item take, void *into,
                                    naula_refusal *refusal) {
    forge_growing_list read = {.size = sizeof(read_item)};
    naula_status status = read_pages(list, &read, take, into, refusal);
    naula_memory_release(read.items);
    return status;
}
