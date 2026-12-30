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

naula_status ci_texts_append(ci_texts *texts, char *text) {
    char **grown =
        text == NULL ? NULL : naula_memory_reallocate(texts->items, (texts->count + 2) * sizeof *texts->items);
    if (grown == NULL) {
        naula_memory_release(text);
        return NAULA_OUT_OF_MEMORY;
    }
    grown[texts->count++] = text;
    grown[texts->count] = NULL;
    texts->items = grown;
    return NAULA_OK;
}

static naula_status read_text(const cJSON *item, const member_path *path, const ci_text_rule *rule, ci_texts *texts,
                              naula_refusal *refusal) {
    if (!cJSON_IsString(item)) {
        return repo_file_refuse(refusal, path, rule->fix, "is not a text");
    }
    if (!rule->is_valid(item->valuestring)) {
        return repo_file_refuse(refusal, path, rule->fix, "\"%.200s\" is out of shape", item->valuestring);
    }
    if (rule->once && ci_texts_hold(texts, item->valuestring)) {
        return repo_file_refuse(refusal, path, rule->fix, "\"%.200s\" is listed twice", item->valuestring);
    }
    return ci_texts_append(texts, naula_memory_duplicate_text(item->valuestring));
}

static naula_status read_part(const cJSON *item, const member_path *path, const ci_text_rule *rule,
                              const ci_scope *scope, ci_texts *texts, naula_refusal *refusal) {
    const ci_input *input = NULL;
    naula_status status = ci_scope_find(scope, item, path, rule->part, &input, refusal);
    if (status != NAULA_OK || input == NULL) {
        return status == NAULA_OK ? read_text(item, path, rule, texts, refusal) : status;
    }
    if (input->kind == CI_INPUT_WORD) {
        return read_text(input->value, &input->path, rule, texts, refusal);
    }
    size_t index = 0;
    for (const cJSON *part = input->value->child; status == NAULA_OK && part != NULL; part = part->next) {
        member_path part_path = member_path_index(&input->path, index++);
        status = read_text(part, &part_path, rule, texts, refusal);
    }
    return status;
}

naula_status ci_texts_read(const cJSON *list, const member_path *path, const ci_text_rule *rule, const ci_scope *scope,
                           ci_texts *texts, naula_refusal *refusal) {
    const ci_input *input = NULL;
    naula_status status = ci_scope_find(scope, list, path, rule->whole, &input, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (input != NULL) {
        return ci_texts_read(input->value, &input->path, rule, NULL, texts, refusal);
    }
    size_t index = 0;
    for (const cJSON *item = cJSON_IsArray(list) ? list->child : NULL; status == NAULA_OK && item != NULL;
         item = item->next) {
        member_path item_path = member_path_index(path, index++);
        status = read_part(item, &item_path, rule, scope, texts, refusal);
    }
    if (status == NAULA_OK && texts->count == 0) {
        return repo_file_refuse(refusal, path, rule->fix, "is not a list of at least one text");
    }
    return status;
}

naula_status ci_texts_read_member(const cJSON *object, const member_path *path, const char *name,
                                  const ci_text_rule *rule, const ci_scope *scope, ci_texts *texts,
                                  naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(object, name);
    member_path list_path = member_path_child(path, name);
    return list == NULL ? NAULA_OK : ci_texts_read(list, &list_path, rule, scope, texts, refusal);
}

void ci_texts_release(ci_texts *texts) {
    for (size_t index = 0; index < texts->count; index++) {
        naula_memory_release(texts->items[index]);
    }
    naula_memory_release(texts->items);
    memset(texts, 0, sizeof *texts);
}
