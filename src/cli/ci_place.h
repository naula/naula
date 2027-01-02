#ifndef NAULA_CI_PLACE_H
#define NAULA_CI_PLACE_H

#include "naula/status.h"

#define CI_FOLDER ".naula"

/**
 * Where `repository` keeps ci.json and ci.resolved.json, as what goes before their names: nothing for the top, or
 * `.naula/`. Refused with `ci-file-missing` where neither holds a ci.json, and with `ci-file-twice` where one of the two
 * files stands outside the folder of the ci.json read, so nobody has to guess which one counts.
 */
naula_status ci_place_find(const char *repository, const char **folder, naula_refusal *refusal);

#endif
