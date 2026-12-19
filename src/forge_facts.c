#include "forge_common.h"

#include <math.h>

#include "naula/memory.h"
#include "repository_internal.h"

#define BYTES_PER_SIZE_STEP 1024

static void mark_absent(naula_repository *out, naula_repository_fact fact) {
    out->absent |= (uint32_t)fact;
}

/** A member the answer does not hold: the host states none, unless it may say so in another answer. */
static void settle_missing(const forge_silence *silence, naula_repository *out, naula_repository_fact fact) {
    if (!(silence->missing & (uint32_t)fact)) {
        mark_absent(out, fact);
    }
}

static naula_status fill_text(const cJSON *item, const forge_silence *silence, naula_repository *out,
                              naula_repository_fact fact) {
    if (item == NULL) {
        settle_missing(silence, out, fact);
        return NAULA_OK;
    }
    int is_empty = cJSON_IsNull(item) || (cJSON_IsString(item) && item->valuestring[0] == '\0');
    if (is_empty && !(silence->empty & (uint32_t)fact)) {
        mark_absent(out, fact);
    }
    return is_empty || !cJSON_IsString(item) ? NAULA_OK : naula_repository_state_text(out, fact, item->valuestring);
}

static void fill_flag(const cJSON *item, const forge_silence *silence, naula_repository *out, naula_repository_fact fact) {
    if (item == NULL) {
        settle_missing(silence, out, fact);
    } else if (cJSON_IsBool(item)) {
        naula_repository_state_flag(out, fact, cJSON_IsTrue(item));
    }
}

/** @implNote The largest size a double holds exactly is 2^53 - 1 steps, which is also the most int64_t holds in bytes. */
static void fill_size(const cJSON *item, const forge_silence *silence, naula_repository *out) {
    if (item == NULL) {
        settle_missing(silence, out, NAULA_FACT_SIZE_BYTES);
    } else if (cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= FORGE_LARGEST_EXACT_INTEGER &&
               floor(item->valuedouble) == item->valuedouble) {
        out->size_bytes = (int64_t)item->valuedouble * BYTES_PER_SIZE_STEP;
        out->stated |= NAULA_FACT_SIZE_BYTES;
    }
}

static int is_topics_list(const cJSON *list) {
    for (const cJSON *topic = cJSON_IsArray(list) ? list->child : NULL; topic != NULL; topic = topic->next) {
        if (!cJSON_IsString(topic) || topic->valuestring[0] == '\0') {
            return 0;
        }
    }
    return cJSON_IsArray(list) || cJSON_IsNull(list);
}

naula_status naula_forge_fill_topics(const cJSON *list, naula_repository *out) {
    if (!is_topics_list(list)) {
        return NAULA_OK;
    }
    size_t count = (size_t)cJSON_GetArraySize(list);
    char **topics = naula_memory_allocate((count + 1) * sizeof *topics);
    if (topics == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t index = 0;
    for (const cJSON *topic = list->child; topic != NULL; topic = topic->next) {
        topics[index++] = topic->valuestring;
    }
    naula_status status = naula_repository_state_topics(out, topics, count);
    naula_memory_release(topics);
    return status;
}

naula_status naula_forge_fill_facts(const cJSON *json, const forge_silence *silence, naula_repository *out) {
    if (!naula_repository_covers_facts(out)) {
        return NAULA_OK;
    }
    const cJSON *topics = cJSON_GetObjectItemCaseSensitive(json, "topics");
    fill_flag(cJSON_GetObjectItemCaseSensitive(json, "fork"), silence, out, NAULA_FACT_IS_FORK);
    fill_flag(cJSON_GetObjectItemCaseSensitive(json, "private"), silence, out, NAULA_FACT_IS_PRIVATE);
    fill_size(cJSON_GetObjectItemCaseSensitive(json, "size"), silence, out);
    naula_status status = fill_text(cJSON_GetObjectItemCaseSensitive(json, "description"), silence, out,
                                    NAULA_FACT_DESCRIPTION);
    if (status == NAULA_OK) {
        status = fill_text(cJSON_GetObjectItemCaseSensitive(json, "language"), silence, out, NAULA_FACT_LANGUAGE);
    }
    if (topics == NULL) {
        settle_missing(silence, out, NAULA_FACT_TOPICS);
    }
    return status == NAULA_OK && topics != NULL ? naula_forge_fill_topics(topics, out) : status;
}
