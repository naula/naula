#ifndef NAULA_CI_TOOLS_H
#define NAULA_CI_TOOLS_H

#include "ci_texts.h"

/** Whether `text` has the shape of one exact version, which says nothing of whether naula pins it. */
int ci_tools_is_version(const char *text);

/**
 * Reads the member `tools` of the job `json` into the zeroed `tools`, each as `<name>=<version>` in the order of the file, the
 * one the programs are looked for in. A tool or a version without a pin is refused, and one with none for a system of the
 * job's `systems`, which are linux-x64 where there are none.
 */
naula_status ci_tools_read(const cJSON *json, const member_path *path, const ci_scope *scope, const ci_texts *systems,
                           ci_texts *tools, naula_refusal *refusal);

#endif
