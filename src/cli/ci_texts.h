#ifndef NAULA_CI_TEXTS_H
#define NAULA_CI_TEXTS_H

#include <stddef.h>

#include "cJSON.h"
#include "naula/status.h"
#include "repo_file_internal.h"

/** A list of texts, NULL-terminated behind `count` of them; `items` is NULL for a list the file does not hold. */
typedef struct ci_texts {
    char **items;
    size_t count;
} ci_texts;

/** What each text of a list must be, the fix for one that is not, and whether one may stand there only `once`. */
typedef struct ci_text_rule {
    int (*is_valid)(const char *text);
    const char *fix;
    int once;
} ci_text_rule;

/** Reads a list of at least one text into the zeroed `texts`, which the caller releases whatever this answers. */
naula_status ci_texts_read(const cJSON *list, const member_path *path, const ci_text_rule *rule, ci_texts *texts,
                           naula_refusal *refusal);

/** ci_texts_read for the member `name` of `object`; an absent one leaves `texts` as it is. */
naula_status ci_texts_read_member(const cJSON *object, const member_path *path, const char *name,
                                  const ci_text_rule *rule, ci_texts *texts, naula_refusal *refusal);

int ci_texts_hold(const ci_texts *texts, const char *text);
void ci_texts_release(ci_texts *texts);

#endif
