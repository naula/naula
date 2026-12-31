#ifndef NAULA_ROOT_FILE_INTERNAL_H
#define NAULA_ROOT_FILE_INTERNAL_H

#include "cJSON.h"
#include "naula/layout_apply.h"
#include "repo_file_internal.h"

/** Reads `folders` into a file whose struct holds them; an absent one leaves the list empty. */
naula_status root_folders_read(const cJSON *json, const member_path *path, naula_root_file *file,
                               naula_refusal *refusal);
/** Adds `folders` to `json` where the file holds any; 0 only where memory ran out. */
int root_folders_add(cJSON *json, const naula_root_file *file);
void root_folders_release(naula_root_file *file);

#endif
