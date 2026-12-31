#include "pin_confirm.h"

#include <stdio.h>
#include <string.h>

#include "address_update.h"

static int is_denial(const naula_refusal *refusal) {
    return strcmp(refusal->code, "commit-not-on-home") == 0 || strcmp(refusal->code, "commit-not-in-id") == 0;
}

/** What kept a resolution without a refusal from giving a home to ask: the first home that was not heard, if any. */
static void hear_verdict(const naula_resolution *resolution, naula_refusal *heard) {
    char told[CLI_TOLD_SIZE];
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        if (strcmp(verdict->code, "home-unheard") == 0) {
            naula_refuse(heard, verdict->code, NULL, "%s", cli_verdict_told(verdict, told));
            return;
        }
    }
    naula_refuse(heard, "true-tip-unreadable", NULL, "no home serves its true tip in this run");
}

naula_status pin_find_holder(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                             const naula_repository **holder, naula_refusal *refusal) {
    naula_refusal heard = *refusal;
    int is_denied = 0;
    *holder = NULL;
    for (size_t home = 0; resolution->state == NAULA_CURRENT && home < resolution->home_count; home++) {
        const char *url = resolution->repositories[home].clone_url;
        naula_refusal why = cli_fresh_refusal();
        if (!cli_clone_url_is_allowed(url) || !cli_serves_true_tip(resolution, home)) {
            continue;
        }
        naula_status status =
            cli_history_check_commit(context->history, url, dependency->commit, dependency->reference.id, &why);
        if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
            *holder = status == NAULA_OK ? &resolution->repositories[home] : NULL;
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

naula_status pin_confirm(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                         naula_refusal *refusal) {
    const naula_repository *holder = NULL;
    return pin_find_holder(context, dependency, resolution, &holder, refusal);
}

/** Resolves the entry and confirms its pin; `*why` says what is wrong with one that is denied or was not checked. */
static naula_status resolve_and_confirm(cli_context *context, const naula_dependency *dependency, naula_refusal *why) {
    naula_resolution resolution;
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, &resolution, why);
    if (status != NAULA_OUT_OF_MEMORY) {
        resolution.state = status == NAULA_OK ? resolution.state : NAULA_STALE;
        status = pin_confirm(context, dependency, &resolution, why);
    }
    naula_resolution_release(&resolution);
    return status;
}

static void warn_of(const naula_refusal *why) {
    cli_print_plain_format(stderr, "warning %s: %s", why->code, why->detail);
    fputc('\n', stderr);
}

static naula_status confirm_entry(cli_context *context, const naula_dependency *dependency, const char *entry,
                                  naula_refusal *refusal) {
    naula_refusal why = cli_fresh_refusal();
    if (!address_update_is_confirmable(context, &dependency->reference)) {
        return NAULA_OK;
    }
    naula_status status = resolve_and_confirm(context, dependency, &why);
    if (status != NAULA_REFUSED && status != NAULA_UNREACHABLE) {
        return status;
    }
    naula_refuse(refusal, why.code, why.fix, "%s: %s", entry, why.detail);
    if (status == NAULA_UNREACHABLE) {
        warn_of(refusal);
        *refusal = cli_fresh_refusal();
        return NAULA_OK;
    }
    return status;
}

naula_status pin_confirm_every(cli_context *context, const naula_repo_file *file, size_t first, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        char entry[48];
        naula_refusal why = cli_fresh_refusal();
        snprintf(entry, sizeof entry, "dependencies[%zu]", index);
        if (file->dependencies[index].reference.id == NULL) {
            continue;
        }
        status = confirm_entry(context, &file->dependencies[index], entry, &why);
        if (status == NAULA_REFUSED && index < first) {
            warn_of(&why);
            status = NAULA_OK;
        } else if (status == NAULA_REFUSED) {
            *refusal = why;
        }
    }
    return status;
}
