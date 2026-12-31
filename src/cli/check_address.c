#include "check_address.h"

#include <string.h>

#include "naula/memory.h"
#include "private_address.h"

/** The number of the repo at `address`, 0 where its host is not known, is silent, or has none there. */
static uint64_t number_at(cli_context *context, const char *address) {
    naula_home home;
    char *name = NULL;
    memset(&home, 0, sizeof home);
    uint64_t number = cli_home_for_url(address, &home, &name) ? check_find_number(context, &home, name) : 0;
    naula_home_release(&home);
    naula_memory_release(name);
    return number;
}

static int is_same_home(const naula_place *place, const naula_place *home) {
    naula_reference single = {.size = sizeof single, .at = (naula_place *)place, .at_count = 1};
    return cli_reference_names(&single, home);
}

/** The address the number of `place` answers, NULL where it answered none. */
static const char *answered_address(const naula_resolution *resolution, const naula_place *place) {
    for (size_t home = 0; resolution != NULL && home < resolution->home_count; home++) {
        if (is_same_home(place, &resolution->homes[home])) {
            return resolution->repositories[home].clone_url == NULL ? NULL : resolution->homes[home].url;
        }
    }
    return NULL;
}

static void check_address(check_findings *findings, cli_context *context, const char *label, const naula_place *place,
                          const char *answered) {
    uint64_t found = number_at(context, place->url);
    if (found != 0 && found != place->number) {
        check_add(findings, CHECK_ERROR, "address-mismatch", "run naula update, which writes the address its number answers",
                  "%s gives an address where another repo is now, number %llu and not %llu", label,
                  (unsigned long long)found, (unsigned long long)place->number);
    } else if (answered != NULL) {
        check_add(findings, CHECK_WARNING, "address-moved", "run naula update",
                  "%s gives an address its repo has left; number %llu answers another now", label,
                  (unsigned long long)place->number);
    }
}

void check_addresses(check_findings *findings, cli_context *context, const char *label, const naula_reference *reference,
                     const naula_resolution *resolution) {
    for (size_t index = 0; index < reference->at_count; index++) {
        const naula_place *place = &reference->at[index];
        if (place->kind != NAULA_HOME_PROVIDER || place->url == NULL) {
            continue;
        }
        const char *answered = answered_address(resolution, place);
        if (answered == NULL || strcmp(answered, place->url) != 0) {
            check_address(findings, context, label, place, answered);
        }
    }
}

typedef struct private_report {
    check_findings *findings;
    int is_public;
} private_report;

static void add_private(void *data, const char *entry, naula_visibility visibility) {
    private_report *report = data;
    if (visibility != NAULA_VISIBILITY_PRIVATE) {
        check_add(report->findings, CHECK_WARNING, "private-unchecked", "run it with a credential that sees the repo",
                  "%s names a repo its host did not show, so whether it is private was not checked", entry);
        return;
    }
    check_add(report->findings, report->is_public ? CHECK_ERROR : CHECK_WARNING, "private-address",
              "take that entry out, or make the repo it names public",
              report->is_public ? "%s is the address of a private repo, and this repo is public"
                                : "%s is the address of a private repo, and whether this repo is public is unknown",
              entry);
}

/** The pushed place answers for the repo where it is known, since a checkout in CI keeps none. */
static naula_visibility own_visibility(check_run *run, cli_context *context) {
    naula_visibility visibility = NAULA_VISIBILITY_UNKNOWN;
    naula_refusal refusal = cli_fresh_refusal();
    private_address_silence silence;
    if (run->home_known) {
        return (naula_visibility)run->home_repository.visibility;
    }
    naula_status status = private_address_own_visibility(context, run->repository, &run->file, &visibility,
                                                         &silence, &refusal);
    check_out_of_memory(&run->findings, status);
    return visibility;
}

void check_private_addresses(check_run *run, cli_context *context) {
    naula_visibility own = own_visibility(run, context);
    private_report report = {&run->findings, own == NAULA_VISIBILITY_PUBLIC};
    if (own != NAULA_VISIBILITY_PRIVATE) {
        check_out_of_memory(&run->findings, private_address_each(context, &run->file, add_private, &report));
    }
}
