#ifndef NAULA_CLI_SYNC_SHOWN_H
#define NAULA_CLI_SYNC_SHOWN_H

#include "sync_internal.h"

/** The step in the words a run says it with, NULL for one that changes nothing. Release with naula_memory_release. */
char *sync_step_text(const naula_layout_step *step);

/**
 * Hears one write to a host before any of its repo is sent. A preview keeps it in `context->shown_writes`; the run after
 * it refuses one that is not there as `changed-since-shown`. Without that list every write passes.
 */
naula_status sync_shown_hear_write(cli_context *context, const char *line, naula_refusal *refusal);

/** Refuses what the run is about to do to the disk as `changed-since-shown`, naming each difference to what was shown. */
naula_status sync_shown_compare(const cli_paths *shown, const cli_paths *now, naula_refusal *refusal);

/** The same once part of what was shown is done, so only what was not shown is a difference. */
naula_status sync_shown_refuse_new(const cli_paths *shown, const cli_paths *now, naula_refusal *refusal);

#endif
