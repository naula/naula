#ifndef NAULA_ROOT_FILE_INTERNAL_H
#define NAULA_ROOT_FILE_INTERNAL_H

#include "cJSON.h"
#include "naula/layout_apply.h"
#include "repo_file_internal.h"

/** The members of a reference in `.naula.json`, checked before it is read. */
naula_status root_file_read_reference(const cJSON *json, const member_path *path, naula_reference *reference,
                                      naula_refusal *refusal);
/** NULL only where memory ran out. */
cJSON *root_file_reference_json(const naula_reference *reference);

/** Reads `decisions` into a file whose struct holds them; an absent one leaves every list empty. */
naula_status root_decisions_read(const cJSON *json, const member_path *path, naula_root_file *file,
                                 naula_refusal *refusal);
/** Adds `decisions` to `json` where the file holds any; 0 only where memory ran out. */
int root_decisions_add(cJSON *json, const naula_root_file *file);
void root_decisions_release(naula_root_file *file);

#endif
