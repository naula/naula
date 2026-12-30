#ifndef NAULA_CI_TEXTS_H
#define NAULA_CI_TEXTS_H

#include <stddef.h>

#include "ci_scope.h"

/** A list of texts, NULL-terminated behind `count` of them; `items` is NULL for a list the file does not hold. */
typedef struct ci_texts {
    char **items;
    size_t count;
} ci_texts;

/**
 * What each text of a list must be, the fix for one that is not, whether one may stand there only `once`, and the kinds
 * of input that stand for the `whole` list and for a `part` of it.
 */
typedef struct ci_text_rule {
    int (*is_valid)(const char *text);
    const char *fix;
    int once;
    unsigned whole;
    unsigned part;
} ci_text_rule;

/** Reads a list of at least one text into the zeroed `texts`, which the caller releases whatever this answers. */
naula_status ci_texts_read(const cJSON *list, const member_path *path, const ci_text_rule *rule, const ci_scope *scope,
                           ci_texts *texts, naula_refusal *refusal);

/** ci_texts_read for the member `name` of `object`; an absent one leaves `texts` as it is. */
naula_status ci_texts_read_member(const cJSON *object, const member_path *path, const char *name,
                                  const ci_text_rule *rule, const ci_scope *scope, ci_texts *texts,
                                  naula_refusal *refusal);

/** Takes `text` over and releases it where there is no memory, as for a `text` of NULL. */
naula_status ci_texts_append(ci_texts *texts, char *text);

int ci_texts_hold(const ci_texts *texts, const char *text);
void ci_texts_release(ci_texts *texts);

#endif
