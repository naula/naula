#include "pin_confirm.h"

#include <stdio.h>
#include <string.h>

#include "address_update.h"

static int is_denial(const naula_refusal *refusal) {
    return strcmp(refusal->code, "commit-not-on-home") == 0 || strcmp(refusal->code, "commit-not-in-id") == 0;
}

/** What kept a resolution without a refusal from giving a home to ask: the first home that was not heard, if any. */
static void hear_verdict(const naula_resolution *resolution, naula_refusal *heard) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        if (strcmp(verdict->code, "home-unheard") == 0) {
            naula_refuse(heard, verdict->code, NULL, "%s", verdict->detail);
            return;
        }
    }
    naula_refuse(heard, "true-tip-unreadable", NULL, "no home serves its true tip in this run");
}

naula_status pin_confirm(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                         naula_refusal *refusal) {
    naula_refusal heard = *refusal;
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
        } else {
            heard = why;
        }
    }
    if (is_denied) {
        return NAULA_REFUSED;
    }
    if (heard.code[0] == '\0') {
        hear_verdict(resolution, &heard);
    }
    naula_refuse(refusal, "pin-unchecked", "run it again once its home answers",
                 "whether a home of %s has %s could not be checked: %s: %s", cli_dependency_label(dependency),
                 dependency->commit, heard.code, heard.detail);
    return NAULA_UNREACHABLE;
}

static naula_status confirm_one(cli_context *context, const naula_dependency *dependency, size_t index, int is_own,
                                naula_refusal *refusal) {
    naula_resolution resolution;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, &resolution, &why);
    if (status != NAULA_OUT_OF_MEMORY) {
        resolution.state = status == NAULA_OK ? resolution.state : NAULA_STALE;
        status = pin_confirm(context, dependency, &resolution, &why);
    }
    naula_resolution_release(&resolution);
    if (status == NAULA_REFUSED && is_own) {
        naula_refuse(refusal, why.code, why.fix, "dependencies[%zu]: %s", index, why.detail);
        return status;
    }
    if (status == NAULA_REFUSED || status == NAULA_UNREACHABLE) {
        cli_print_plain_format(stderr, "warning %s: dependencies[%zu]: %s", why.code, index, why.detail);
        fputc('\n', stderr);
        return NAULA_OK;
    }
    return status;
}

naula_status pin_confirm_every(cli_context *context, const naula_repo_file *file, size_t first, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        const naula_dependency *dependency = &file->dependencies[index];
        if (dependency->reference.id != NULL && address_update_is_confirmable(context, &dependency->reference)) {
            status = confirm_one(context, dependency, index, index >= first, refusal);
        }
    }
    return status;
}
