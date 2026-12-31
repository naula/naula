#include "dependency_pin.h"

#include <string.h>

#include "naula/memory.h"

static naula_place *place_at(naula_reference *reference, const char *address) {
    for (size_t index = 0; address != NULL && index < reference->at_count; index++) {
        if (reference->at[index].url != NULL && strcmp(reference->at[index].url, address) == 0) {
            return &reference->at[index];
        }
    }
    return NULL;
}

/** Puts `home` in the place of `there`, an entry of its address alone; one with a number is another repo's and stays. */
static void confirm_there(naula_place *there, naula_place *home, int *is_wider) {
    if (there->kind != NAULA_HOME_URL) {
        naula_place_release(home);
        return;
    }
    naula_place_release(there);
    *there = *home;
    *is_wider = 1;
}

naula_status pin_widen(naula_dependency *dependency, const naula_resolution *resolution, int *is_wider) {
    for (size_t home = 0; home < resolution->home_count; home++) {
        if (!cli_is_named_unasked(resolution, home) ||
            cli_reference_names(&dependency->reference, &resolution->homes[home])) {
            continue;
        }
        naula_reference single;
        naula_reference copied;
        memset(&single, 0, sizeof single);
        single.size = sizeof single;
        single.at = &resolution->homes[home];
        single.at_count = 1;
        naula_status status = cli_reference_copy(&single, &copied);
        naula_place *there = status == NAULA_OK ? place_at(&dependency->reference, copied.at[0].url) : NULL;
        if (there != NULL) {
            confirm_there(there, &copied.at[0], is_wider);
            naula_memory_release(copied.at);
            continue;
        }
        naula_place *grown = status != NAULA_OK ? NULL
                                                : naula_memory_reallocate(dependency->reference.at,
                                                                          (dependency->reference.at_count + 1) * sizeof *grown);
        if (grown == NULL) {
            if (status == NAULA_OK) {
                cli_reference_release(&copied);
            }
            return NAULA_OUT_OF_MEMORY;
        }
        dependency->reference.at = grown;
        grown[dependency->reference.at_count++] = copied.at[0];
        naula_memory_release(copied.at);
        *is_wider = 1;
    }
    return NAULA_OK;
}

int pin_is_silence(naula_status status) {
    return status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE || status == NAULA_NOT_FOUND;
}

int pin_is_spent(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_REFUSED && strcmp(refusal->code, "rate_limited") == 0;
}

/** Whether the homes that did answer contradict each other, which no spent host explains. */
static int is_contradicted(const naula_refusal *refusal) {
    return strcmp(refusal->code, "id-contested") == 0 || strcmp(refusal->code, "history-rewritten") == 0;
}

/**
 * Refuses `rate_limited`, with what the host said, where a home of the dependency is on a host whose request budget is
 * spent: what custody then answers is of a home heard in part, and says nothing of the dependency.
 *
 * @implNote A lookup here sends nothing: a spent host is asked no more, and a home that answered is remembered. One that
 * was silent, gone or refused the credential is not, so it is left out.
 */
static naula_status refuse_spent_host(cli_context *context, const naula_resolution *resolution, naula_refusal *refusal) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        const naula_place *place = &verdict->home;
        naula_repository repository;
        naula_refusal why = cli_fresh_refusal();
        if (place->kind != NAULA_HOME_PROVIDER || place->number == 0 || verdict->hidden ||
            strcmp(verdict->code, "home-unheard") == 0) {
            continue;
        }
        naula_status status = cli_history_lookup(context->history, place, &repository, &why);
        if (status == NAULA_OK) {
            naula_repository_release(&repository);
        } else if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        } else if (pin_is_spent(status, &why)) {
            *refusal = why;
            return status;
        }
    }
    return NAULA_OK;
}

naula_status pin_resolve(cli_context *context, const naula_dependency *dependency, naula_resolution *resolution,
                         naula_refusal *refusal) {
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, resolution, refusal);
    int is_answered =
        status == NAULA_OK && resolution->state == NAULA_CURRENT && cli_serving_repository(resolution) != NULL;
    if (is_answered || status == NAULA_OUT_OF_MEMORY || (status != NAULA_OK && is_contradicted(refusal))) {
        return status;
    }
    naula_status spent = refuse_spent_host(context, resolution, refusal);
    return spent != NAULA_OK ? spent : status;
}

int pin_needs_a_look(naula_status status, const naula_refusal *why) {
    static const char *const plain[] = {"nested-unknown", "nested-ambiguous", "nested-unread", "missing_file_or_ref"};
    for (size_t index = 0; index < sizeof plain / sizeof plain[0]; index++) {
        if (strcmp(why->code, plain[index]) == 0) {
            return pin_is_silence(status);
        }
    }
    return status != NAULA_OK;
}

/** Why the dependency, pinned as it is now, cannot be taken with every name its `nested` holds; "" when it can. */
static naula_status weigh_nested(cli_context *context, nested_files *files, const naula_dependency *dependency,
                                 int *is_incomplete, naula_refusal *why) {
    size_t count = 0;
    char *const *names = naula_dependency_nested(dependency, &count);
    *why = cli_fresh_refusal();
    for (size_t index = 0; index < count; index++) {
        const naula_dependency *found = NULL;
        char *place = NULL;
        naula_status status = nested_find(context, files, dependency, NULL, names[index], &found, &place, why);
        naula_memory_release(place);
        if (status != NAULA_OK) {
            *is_incomplete |= pin_needs_a_look(status, why);
            return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
        }
    }
    return NAULA_OK;
}

/** Where no home could be read any more, gives the reason the host of one gave in place of that. */
static naula_status name_host_reason(cli_context *context, const naula_dependency *dependency, naula_refusal *why) {
    naula_resolution resolution;
    naula_refusal said = cli_fresh_refusal();
    char told[CLI_TOLD_SIZE];
    naula_status status = pin_resolve(context, dependency, &resolution, &said);
    for (size_t index = 0; !pin_is_spent(status, &said) && index < resolution.verdict_count; index++) {
        if (strcmp(resolution.verdicts[index].code, "home-unheard") == 0) {
            naula_refuse(&said, "home-unheard", NULL, "%s", cli_verdict_told(&resolution.verdicts[index], told));
            break;
        }
    }
    if (pin_is_spent(status, &said) || strcmp(said.code, "home-unheard") == 0) {
        naula_refuse(why, said.code, said.fix, "its repo.json could not be read: %.400s", said.detail);
    }
    naula_resolution_release(&resolution);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** Whether the file at the commit pinned before was one naula reads, or whether that cannot be known. */
static naula_status had_a_file(cli_context *context, nested_files *files, const naula_dependency *dependency, char *pinned,
                               int *had) {
    naula_dependency before = *dependency;
    naula_refusal why = cli_fresh_refusal();
    char *name = NULL;
    before.commit = pinned;
    naula_status status = nested_import_name(context, files, &before, &name, &why);
    naula_memory_release(name);
    *had = status == NAULA_OK ||
           (strcmp(why.code, "nested-unread") != 0 && strcmp(why.code, "missing_file_or_ref") != 0);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

naula_status pin_weigh(cli_context *context, nested_files *files, const naula_dependency *dependency, char *pinned, char **name,
                       int *is_incomplete, naula_refusal *why) {
    *why = cli_fresh_refusal();
    naula_status status = nested_import_name(context, files, dependency, name, why);
    int is_refused = status != NAULA_OK && strcmp(why->code, "missing_file_or_ref") != 0;
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (is_refused && strcmp(why->code, "nested-unread") == 0) {
        status = had_a_file(context, files, dependency, pinned, &is_refused);
    } else if (is_refused) {
        status = name_host_reason(context, dependency, why);
    }
    if (status == NAULA_OUT_OF_MEMORY || is_refused) {
        *is_incomplete = 1;
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    return weigh_nested(context, files, dependency, is_incomplete, why);
}
