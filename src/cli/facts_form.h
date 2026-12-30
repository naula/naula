#ifndef NAULA_CLI_FACTS_FORM_H
#define NAULA_CLI_FACTS_FORM_H

/** The form of facts.json: what stands where, in which order, and how a fact that is not known is written. */

#include "cJSON.h"
#include "naula/provider.h"

/** Adds `value` to `holder`, which owns it from then on, and sets `out_of_memory` where either is missing. */
void facts_form_add(cJSON *holder, const char *name, cJSON *value, int *out_of_memory);

/** `{ "unread": reason }` */
cJSON *facts_form_unread(const char *reason);

/** Name, kind, address, title and description. */
cJSON *facts_form_account(const naula_public_account *account, int *out_of_memory);

/** Everything of a repo but its releases. */
cJSON *facts_form_repository(const naula_public_repository *repository, int *out_of_memory);

/** The newest first. Orders `releases`. */
cJSON *facts_form_releases(naula_public_releases *releases, int *out_of_memory);

cJSON *facts_form_names(char **names, size_t count, int *out_of_memory);

/** By their letters whatever their case, then by their bytes, so no two different names count as equal. */
int facts_form_compare_names(const char *left, const char *right);

void facts_form_order_names(char **names, size_t count);
void facts_form_order_repositories(naula_public_repository *repositories, size_t count);

#endif
