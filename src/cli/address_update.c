#include "address_update.h"

#include <stdio.h>
#include <string.h>

#include "address_pin.h"
#include "naula/memory.h"

int address_update_is_confirmable(const cli_context *context, const naula_reference *reference) {
    for (size_t index = 0; index < reference->at_count; index++) {
        const naula_place *place = &reference->at[index];
        naula_refusal ignored = cli_fresh_refusal();
        if (place->kind == NAULA_HOME_WEB || (place->kind == NAULA_HOME_PROVIDER &&
                                              naula_providers_find(context->providers, place->provider, &ignored) != NULL)) {
            return 1;
        }
    }
    return 0;
}

/** Whether the address serves `commit` as a later one of the pinned repo; `*count` is how many commits it brings. */
static naula_status is_later(cli_context *context, const naula_dependency *dependency, const char *url, const char *commit,
                             int *is_ahead, size_t *count, naula_refusal *why) {
    *is_ahead = 0;
    naula_status status = cli_history_check_commit(context->history, url, commit, dependency->reference.id, why);
    if (status == NAULA_OK) {
        status = cli_history_ahead(context->history, url, dependency->commit, commit, is_ahead, count, why);
    }
    *is_ahead = status == NAULA_OK && *is_ahead && *count > 0;
    return status;
}

/** Takes the first accepted commit this address serves as a later one. The yes is what vouches for it, not the address. */
static naula_status take_accepted(cli_context *context, const naula_dependency *dependency, const char *url,
                                  accepted_commits *accepted, address_advance *found) {
    for (size_t index = 0; index < accepted->arguments->accept_commit_count; index++) {
        const char *commit = accepted->arguments->accept_commit[index];
        naula_refusal ignored = cli_fresh_refusal();
        size_t count = 0;
        int is_ahead = 0;
        if (is_later(context, dependency, url, commit, &is_ahead, &count, &ignored) == NAULA_OUT_OF_MEMORY) {
            return NAULA_OUT_OF_MEMORY;
        }
        if (is_ahead) {
            accepted->is_used[index] = 1;
            snprintf(found->commit, sizeof found->commit, "%s", commit);
            found->count = count;
            return NAULA_OK;
        }
    }
    return NAULA_OK;
}

static naula_status say_newest(cli_context *context, const naula_dependency *dependency, const char *address,
                               const char *url, address_advance *found, int *is_newer) {
    char tip[65];
    size_t count = 0;
    int is_ahead = 0;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = cli_history_newest(context->history, url, tip, &why);
    if (status == NAULA_OK && strcmp(tip, dependency->commit) == 0) {
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = is_later(context, dependency, url, tip, &is_ahead, &count, &why);
    }
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (is_ahead) {
        cli_print_plain_format(stdout, "  %s stands at %s, %zu commit%s newer", address, tip, count, count == 1 ? "" : "s");
        *is_newer = 1;
    } else if (status == NAULA_OK) {
        cli_print_plain_format(stdout, "  %s stands at %s, which does not hold the commit pinned now", address, tip);
    } else {
        cli_print_plain_format(stdout, "  %s gives no newer commit naula can read: %s", address, why.detail);
        found->is_left = 1;
    }
    putchar('\n');
    return NAULA_OK;
}

static naula_status ask_address(cli_context *context, const naula_dependency *dependency, const char *address,
                                accepted_commits *accepted, address_advance *found, int *is_newer) {
    char *url = address_fetch_url(address);
    if (url == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = take_accepted(context, dependency, url, accepted, found);
    if (status == NAULA_OK && found->commit[0] == '\0') {
        status = say_newest(context, dependency, address, url, found, is_newer);
    }
    naula_memory_release(url);
    return status;
}

naula_status address_update_find(cli_context *context, const naula_dependency *dependency, const char *title,
                                 accepted_commits *accepted, address_advance *found) {
    const naula_reference *reference = &dependency->reference;
    int is_newer = 0;
    naula_status status = NAULA_OK;
    memset(found, 0, sizeof *found);
    for (size_t index = 0; status == NAULA_OK && found->commit[0] == '\0' && index < reference->at_count; index++) {
        if (reference->at[index].url != NULL) {
            status = ask_address(context, dependency, reference->at[index].url, accepted, found, &is_newer);
        }
    }
    if (status != NAULA_OK || found->commit[0] != '\0') {
        found->is_left = 0;
        return status;
    }
    if (is_newer) {
        cli_print_plain_format(stdout, "left %s: no provider confirms its number, so naula cannot tell whether its owner is "
                                       "still the same, however many addresses agree; if you know the commit is theirs, run "
                                       "naula update --accept-commit <the whole commit>", title);
    } else if (found->is_left) {
        cli_print_plain_format(stdout, "left %s: not every address of it answered", title);
    } else {
        cli_print_plain_format(stdout, "current %s", title);
    }
    putchar('\n');
    found->is_left |= is_newer;
    return NAULA_OK;
}

naula_status address_update_check_used(const accepted_commits *accepted, naula_refusal *refusal) {
    for (size_t index = 0; index < accepted->arguments->accept_commit_count; index++) {
        if (!accepted->is_used[index]) {
            naula_refuse(refusal, "commit-not-offered", "run naula update without it to see what is offered",
                         "%s is no newer commit that waits for a yes: a dependency whose number a provider can confirm takes none, "
                         "and any other must be served it, with its pin in its history, by an address in at",
                         accepted->arguments->accept_commit[index]);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

naula_status address_update_warn_of_a_new_owner(cli_context *context, const naula_dependency *dependency) {
    for (size_t index = 0; index < dependency->reference.at_count; index++) {
        const naula_place *place = &dependency->reference.at[index];
        if (place->kind != NAULA_HOME_PROVIDER || place->url == NULL) {
            continue;
        }
        char tip[65];
        char *url = address_fetch_url(place->url);
        naula_refusal ignored = cli_fresh_refusal();
        if (url == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        if (cli_history_newest(context->history, url, tip, &ignored) == NAULA_OK) {
            cli_print_plain_format(stdout, "  %s still answers though number %llu does not: someone else may hold its name, so "
                                           "nothing newer is taken from it", place->url, (unsigned long long)place->number);
            putchar('\n');
        }
        naula_memory_release(url);
    }
    return NAULA_OK;
}

static naula_status follow_home(naula_place *place, const naula_place *home, const char *title, int *is_changed) {
    if (place->url == NULL || home->url == NULL || strcmp(place->url, home->url) == 0) {
        return NAULA_OK;
    }
    char *address = naula_memory_duplicate_text(home->url);
    if (address == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cli_print_plain_format(stdout, "readdress %s: number %llu is at %s now, no longer at %s", title,
                           (unsigned long long)place->number, address, place->url);
    putchar('\n');
    naula_memory_release(place->url);
    place->url = address;
    *is_changed = 1;
    return NAULA_OK;
}

naula_status address_update_follow(naula_dependency *dependency, const naula_resolution *resolution, const char *title,
                                   int *is_changed) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < dependency->reference.at_count; index++) {
        naula_place *place = &dependency->reference.at[index];
        naula_reference single = {.size = sizeof single, .at = place, .at_count = 1};
        for (size_t home = 0; status == NAULA_OK && home < resolution->home_count; home++) {
            int is_answered = place->kind == NAULA_HOME_PROVIDER && resolution->repositories[home].clone_url != NULL &&
                              cli_reference_names(&single, &resolution->homes[home]);
            status = is_answered ? follow_home(place, &resolution->homes[home], title, is_changed) : NAULA_OK;
        }
    }
    return status;
}
