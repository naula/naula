#ifndef NAULA_DECIDE_SANDBOX_H
#define NAULA_DECIDE_SANDBOX_H

#include "decide/decide_exchange.h"
#include "naula/status.h"

/** What Lua may hold at once while it decides about one repo, settings and facts included. */
#define DECIDE_MEMORY_LIMIT (64u * 1024u * 1024u)

/**
 * Asks the question's script about each subject in order, in a Lua state made for that one alone, and stops at the first
 * that fails. Nothing here bounds time: the caller's process is ended instead. NAULA_OUT_OF_MEMORY is the system's memory
 * running out, never the script's own limit, which is a verdict. Release the verdict with decide_verdict_release.
 */
naula_status decide_sandbox_run(const decide_question *question, decide_verdict *verdict);

#endif
