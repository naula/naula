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

static naula_status follow_home(naula_place *place, const naula_place *home, int is_public, const char *title,
                                int *is_changed) {
    if (place->url == NULL || home->url == NULL || strcmp(place->url, home->url) == 0) {
        return NAULA_OK;
    }
    char *address = naula_memory_duplicate_text(home->url);
    if (address == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cli_print_plain_format(stdout, "readdress %s: number %llu is at %s now, no longer at %s", title,
                           (unsigned long long)place->number, is_public ? address : "another address", place->url);
    putchar('\n');
    naula_memory_release(place->url);
    place->url = address;
    *is_changed = 1;
    return NAULA_OK;
}

static int is_answer_for(const naula_place *place, const naula_resolution *resolution, size_t home) {
    naula_place asked = *place;
    naula_reference single = {.size = sizeof single, .at = &asked, .at_count = 1};
    return place->kind == NAULA_HOME_PROVIDER && resolution->repositories[home].clone_url != NULL &&
           cli_reference_names(&single, &resolution->homes[home]);
}

static int is_answered(const naula_place *place, const naula_resolution *resolution) {
    for (size_t home = 0; home < resolution->home_count; home++) {
        if (is_answer_for(place, resolution, home)) {
            return 1;
        }
    }
    return 0;
}

/** Whether another place has the address of the one at `index` and a better claim to it: a number that answers there. */
static int is_outdone(const naula_reference *reference, size_t index, const naula_resolution *resolution) {
    const naula_place *place = &reference->at[index];
    for (size_t other = 0; other < reference->at_count; other++) {
        const naula_place *rival = &reference->at[other];
        if (other != index && place->url != NULL && rival->url != NULL && strcmp(place->url, rival->url) == 0 &&
            is_answered(rival, resolution) && !is_answered(place, resolution)) {
            return 1;
        }
    }
    return 0;
}

/** @implNote After every number was followed: before that, a place may hold an address it is about to leave. */
static void drop_outdone(naula_reference *reference, const naula_resolution *resolution) {
    size_t index = 0;
    while (index < reference->at_count) {
        if (!is_outdone(reference, index, resolution)) {
            index++;
            continue;
        }
        naula_place_release(&reference->at[index]);
        reference->at_count--;
        memmove(&reference->at[index], &reference->at[index + 1],
                (reference->at_count - index) * sizeof *reference->at);
    }
}

naula_status address_update_follow(naula_dependency *dependency, const naula_resolution *resolution, const char *title,
                                   int *is_changed) {
    naula_reference *reference = &dependency->reference;
    int is_followed = 0;
    for (size_t index = 0; index < reference->at_count; index++) {
        for (size_t home = 0; home < resolution->home_count; home++) {
            naula_place *place = &reference->at[index];
            if (is_answer_for(place, resolution, home) &&
                follow_home(place, &resolution->homes[home],
                            resolution->repositories[home].visibility == NAULA_VISIBILITY_PUBLIC, title,
                            &is_followed) != NAULA_OK) {
                return NAULA_OUT_OF_MEMORY;
            }
        }
    }
    if (is_followed) {
        drop_outdone(reference, resolution);
        *is_changed = 1;
    }
    return NAULA_OK;
}
