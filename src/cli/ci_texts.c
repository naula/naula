#include "ci_texts.h"

#include <string.h>

#include "naula/memory.h"

int ci_texts_hold(const ci_texts *texts, const char *text) {
    for (size_t index = 0; index < texts->count; index++) {
        if (strcmp(texts->items[index], text) == 0) {
            return 1;
        }
    }
    return 0;
}

naula_status ci_texts_read(const cJSON *list, const member_path *path, const ci_text_rule *rule, ci_texts *texts,
                           naula_refusal *refusal) {
    if (!cJSON_IsArray(list) || list->child == NULL) {
        return repo_file_refuse(refusal, path, rule->fix, "is not a list of at least one text");
    }
    texts->items = repo_file_allocate_array((size_t)cJSON_GetArraySize(list) + 1, sizeof *texts->items);
    if (texts->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const cJSON *item = list->child; item != NULL; item = item->next) {
        member_path item_path = member_path_index(path, texts->count);
        if (!cJSON_IsString(item)) {
            return repo_file_refuse(refusal, &item_path, rule->fix, "is not a text");
        }
        if (!rule->is_valid(item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, rule->fix, "\"%.200s\" is out of shape", item->valuestring);
        }
        if (rule->once && ci_texts_hold(texts, item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, rule->fix, "\"%.200s\" is listed twice", item->valuestring);
        }
        texts->items[texts->count] = naula_memory_duplicate_text(item->valuestring);
        if (texts->items[texts->count] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        texts->count++;
    }
    return NAULA_OK;
}

void ci_texts_release(ci_texts *texts) {
    for (size_t index = 0; index < texts->count; index++) {
        naula_memory_release(texts->items[index]);
    }
    naula_memory_release(texts->items);
    memset(texts, 0, sizeof *texts);
}

naula_status ci_texts_read_member(const cJSON *object, const member_path *path, const char *name,
                                  const ci_text_rule *rule, ci_texts *texts, naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(object, name);
    member_path list_path = member_path_child(path, name);
    return list == NULL ? NAULA_OK : ci_texts_read(list, &list_path, rule, texts, refusal);
}
