#ifndef NAULA_CLI_SYNC_DECIDE_H
#define NAULA_CLI_SYNC_DECIDE_H

#include "sync_internal.h"

/**
 * Asks the scripts of the root's `decisions` where each repo's link goes and whether it is cloned, and gives the model
 * their answers: in order, each script only about the repos none before it answered for. Every script file is read and held
 * against its sha256 before the first one runs. Any that is missing, changed or fails refuses the run, before anything is
 * written.
 *
 * Not asked are a repo no org lays out, the category of an archived one, whose link goes to `archive`, and the download of
 * one that is there already, declares an org, holds its rules, or is the one `naula clone` or `naula new` names.
 *
 * What a preview was answered stays in the request, so the run a person said yes to asks nothing again.
 */
naula_status sync_decide(cli_context *context, sync_request *request, sync_model *model, naula_refusal *refusal);

/** Whether the root decides anything through a script. */
int sync_has_scripts(const sync_request *request);

/** A repo naula is about to create, told to the scripts before any host is. `repository` holds what it is made with. */
typedef struct sync_new_repo {
    const char *name;
    const char *id;
    const naula_org_declaration *org;
    const naula_place *home;
    const naula_repository *repository;
} sync_new_repo;

/** Asks for the category of `repo` and keeps the answer for the run that lays it out. */
naula_status sync_decide_new(sync_request *request, const sync_new_repo *repo, naula_refusal *refusal);

#endif
