#include <string.h>

#include "forge_common.h"
#include "naula/memory.h"

static void release_check(naula_check *check) {
    naula_memory_release(check->workflow);
    naula_memory_release(check->branch);
    naula_memory_release(check->url);
}

void naula_check_list_release(naula_check *checks, size_t count) {
    for (size_t index = 0; index < count; index++) {
        release_check(&checks[index]);
    }
    naula_memory_release(checks);
}

naula_check_state naula_forge_status_state(const char *state) {
    if (strcmp(state, "success") == 0) {
        return NAULA_CHECK_PASSED;
    }
    if (strcmp(state, "skipped") == 0) {
        return NAULA_CHECK_SKIPPED;
    }
    return strcmp(state, "pending") == 0 || strcmp(state, "running") == 0 ? NAULA_CHECK_RUNNING : NAULA_CHECK_FAILED;
}

static int duplicate(const char *text, char **slot) {
    *slot = NULL;
    return text == NULL || (*slot = naula_memory_duplicate_text(text)) != NULL;
}

static int make_room(forge_check_list *list) {
    if (list->count < list->capacity) {
        return 1;
    }
    size_t capacity = list->capacity == 0 ? 8 : list->capacity * 2;
    naula_check *items = naula_memory_reallocate(list->items, capacity * sizeof *items);
    if (items == NULL) {
        return 0;
    }
    list->items = items;
    list->capacity = capacity;
    return 1;
}

naula_status naula_forge_add_check(forge_check_list *list, const naula_check *described) {
    if (!make_room(list)) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_check added = *described;
    added.size = sizeof added;
    added.workflow = added.branch = added.url = NULL;
    if (!duplicate(described->workflow, &added.workflow) || !duplicate(described->branch, &added.branch) ||
        !duplicate(described->url, &added.url)) {
        release_check(&added);
        return NAULA_OUT_OF_MEMORY;
    }
    list->items[list->count++] = added;
    return NAULA_OK;
}

naula_status naula_forge_hand_over_checks(naula_status status, forge_check_list *list, naula_check **out,
                                          size_t *count) {
    if (status != NAULA_OK) {
        naula_check_list_release(list->items, list->count);
        return status;
    }
    *out = list->items;
    *count = list->count;
    return NAULA_OK;
}
