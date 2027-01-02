#ifndef NAULA_CI_TOOL_PLACE_H
#define NAULA_CI_TOOL_PLACE_H

#include "ci_texts.h"

/**
 * Places each of `tools`, as ci_tools_read leaves them, for this system in naula's cache, unless an earlier run did, and puts
 * the variables a command finds them by into the zeroed `variables`: PATH, with their programs before all others, and for a
 * JDK its JAVA_HOME. An archive is unpacked only once its bytes have the sha256 naula pins. Where one is not in the cache,
 * `offline` refuses it with `ci-tool-not-fetched`.
 */
naula_status ci_tools_place(const ci_texts *tools, int offline, ci_texts *variables, naula_refusal *refusal);

#endif
