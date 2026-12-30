#ifndef NAULA_CLI_FACTS_FORM_H
#define NAULA_CLI_FACTS_FORM_H

/** The form of facts.json, schema/facts.schema.json: what stands where, in which order, and how an unknown fact is written. */

#include "cJSON.h"
#include "naula/provider.h"

/** Each adds `value` to `holder`, which owns it from then on, and sets `out_of_memory` where either is missing. */
void facts_form_add(cJSON *holder, const char *name, cJSON *value, int *out_of_memory);
void facts_form_append(cJSON *list, cJSON *value, int *out_of_memory);

/** `{ "unread": reason }` */
cJSON *facts_form_unread(const char *reason);

/** Name, kind, address, title and description. */
cJSON *facts_form_account(const naula_public_account *account, int *out_of_memory);

/** Everything of a repo but its releases. */
cJSON *facts_form_repository(const naula_public_repository *repository, int *out_of_memory);

/** The newest first. Orders `releases`. */
cJSON *facts_form_releases(naula_public_releases *releases, int *out_of_memory);

/** By name, each once. Orders `names`. */
cJSON *facts_form_names(char **names, size_t count);

/** A whole number with all its digits. */
cJSON *facts_form_count(uint64_t count);

void facts_form_order_repositories(naula_public_repository *repositories, size_t count);

#endif
