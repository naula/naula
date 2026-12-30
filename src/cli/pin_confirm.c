#include "pin_confirm.h"

#include <stdio.h>
#include <string.h>

#include "address_update.h"

static int is_denial(const naula_refusal *refusal) {
    return strcmp(refusal->code, "commit-not-on-home") == 0 || strcmp(refusal->code, "commit-not-in-id") == 0;
}

naula_status pin_confirm(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                         naula_refusal *refusal) {
    int is_denied = 0;
    for (size_t home = 0; resolution->state == NAULA_CURRENT && home < resolution->home_count; home++) {
        const char *url = resolution->repositories[home].clone_url;
        naula_refusal why = cli_fresh_refusal();
        if (!cli_clone_url_is_allowed(url) || !cli_serves_true_tip(resolution, home)) {
            continue;
        }
        naula_status status =
            cli_history_check_commit(context->history, url, dependency->commit, dependency->reference.id, &why);
        if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (is_denial(&why)) {
            is_denied = 1;
            *refusal = why;
        }
    }
    if (is_denied) {
        return NAULA_REFUSED;
    }
    naula_refuse(refusal, "pin-unchecked", "run it again once its home answers",
                 "no home of %s answered, so whether one of them has %s was not checked", cli_dependency_label(dependency),
                 dependency->commit);
    return NAULA_UNREACHABLE;
}

static naula_status confirm_one(cli_context *context, const naula_dependency *dependency, size_t index,
                                naula_refusal *refusal) {
    naula_resolution resolution;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, &resolution, &why);
    if (status != NAULA_OUT_OF_MEMORY) {
        resolution.state = status == NAULA_OK ? resolution.state : NAULA_STALE;
        status = pin_confirm(context, dependency, &resolution, &why);
    }
    naula_resolution_release(&resolution);
    if (status == NAULA_REFUSED) {
        naula_refuse(refusal, why.code, why.fix, "dependencies[%zu]: %s", index, why.detail);
    } else if (status == NAULA_UNREACHABLE) {
        cli_print_plain_format(stderr, "warning pin-unchecked: dependencies[%zu]: %s", index, why.detail);
        fputc('\n', stderr);
    }
    return status == NAULA_UNREACHABLE ? NAULA_OK : status;
}

naula_status pin_confirm_every(cli_context *context, const naula_repo_file *file, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        const naula_dependency *dependency = &file->dependencies[index];
        if (dependency->reference.id != NULL && address_update_is_confirmable(context, &dependency->reference)) {
            status = confirm_one(context, dependency, index, refusal);
        }
    }
    return status;
}
