#ifndef NAULA_CLI_SYNC_ASK_H
#define NAULA_CLI_SYNC_ASK_H

#include "sync_internal.h"

/**
 * Refuses, before anything is read, a command that would have to ask and has nobody to: without a terminal it takes
 * `--yes`, or `--dry-run` where it has one.
 */
naula_status sync_can_ask(const cli_arguments *arguments, naula_refusal *refusal);

/**
 * Says what the run would write, on the hosts, in `.naula.json` and on the disk, by running it whole as a dry run in a
 * context of its own; what it was answered stays in the request for the run itself. A run stopped partway earlier is
 * finished first, since a person said yes to it then. A dry run that laid the root out and still ends in a refusal, as
 * where one id is contested, is no refusal here: the run after it ends the same way. With `--yes` it runs only where
 * scripts decide, so that one that fails does so before a host is written to.
 *
 * The caller holds the root's lock from here until the run is done, so what was said is what is carried out.
 */
naula_status sync_preview(const cli_arguments *arguments, sync_request *request, naula_refusal *refusal);

/** Asks whether to carry out what sync_preview said, refusing a no as `not-confirmed`. Nothing to change asks nothing. */
naula_status sync_confirm(const cli_arguments *arguments, const sync_request *request, naula_refusal *refusal);

/** sync_preview, sync_confirm and sync_run under one hold of the root's lock; a dry run is sync_run alone. */
naula_status sync_run_asked(const cli_arguments *arguments, cli_context *context, sync_request *request,
                            naula_refusal *refusal);

#endif
