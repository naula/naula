#include <stdio.h>
#include <string.h>

#include "resolve_internal.h"

#define PLACE_TEXT_SIZE 160
#define CONTESTED_FIX "delete or rename the repo.json of the repo in that account that is not the repo's own"

static candidate *at(const resolver *subject, size_t index) {
    return subject->candidates[index];
}

static int is_heard_by_number(const candidate *home) {
    return home->known && home->reach == REACH_HEARD && home->place.kind == NAULA_HOME_PROVIDER &&
           home->place.number != 0 && home->repository.account != NULL;
}

static int share_an_account(const candidate *one, const candidate *other) {
    return strcmp(one->place.provider, other->place.provider) == 0 &&
           naula_resolver_same_host(one->place.provider, one->place.host, other->place.host) &&
           one->place.number != other->place.number &&
           naula_resolver_equals_ignoring_case(one->repository.account, other->repository.account);
}

static int is_contested(const candidate *home) {
    return strcmp(home->code, "id-contested") == 0;
}

/** Names the first rival a home met; its reach is closed once every pair is weighed, so a third number is met too. */
static void settle_one(resolver *subject, candidate *home, const candidate *rival) {
    if (is_contested(home)) {
        return;
    }
    char text[PLACE_TEXT_SIZE];
    naula_candidate_text(rival, text, sizeof text);
    home->admitted = 0;
    home->fix = CONTESTED_FIX;
    naula_candidate_settle(home, "id-contested",
                           "it and %s are two repos of %s account %s serving %s, and one account holds one repo of an "
                           "id",
                           text, home->place.provider, home->repository.account, subject->id_text);
    subject->contested = 1;
}

/** Whether both homes serve the id, asked only once two numbers of one account are met. */
static naula_status both_serve(resolver *subject, size_t one, size_t other, int *serve) {
    int first = 0;
    int second = 0;
    naula_status status = naula_resolver_holds_id(subject, one, &first);
    if (status == NAULA_OK && first) {
        status = naula_resolver_holds_id(subject, other, &second);
    }
    *serve = first && second;
    return status;
}

naula_status naula_custody_settle_contested(resolver *subject) {
    for (size_t one = 0; one < subject->count; one++) {
        for (size_t other = one + 1; other < subject->count; other++) {
            if (!is_heard_by_number(at(subject, one)) || !is_heard_by_number(at(subject, other)) ||
                !share_an_account(at(subject, one), at(subject, other))) {
                continue;
            }
            int serve = 0;
            naula_status status = both_serve(subject, one, other, &serve);
            if (status != NAULA_OK) {
                return status;
            }
            if (serve) {
                settle_one(subject, at(subject, one), at(subject, other));
                settle_one(subject, at(subject, other), at(subject, one));
            }
        }
    }
    for (size_t index = 0; index < subject->count; index++) {
        if (is_contested(at(subject, index))) {
            at(subject, index)->reach = REACH_REFUSED;
        }
    }
    return NAULA_OK;
}

/** Makes known and reads the repo the provider finds under `home`'s account by `name`, when it is another number. */
static naula_status know_named(resolver *subject, const candidate *home, const char *name) {
    const naula_provider *provider = naula_providers_find(subject->session->providers, home->place.provider, NULL);
    if (provider == NULL) {
        return NAULA_OK;
    }
    uint64_t found = 0;
    naula_refusal refusal = naula_resolver_fresh_refusal();
    naula_status status =
        provider->find(provider->context, home->place.host, home->repository.account, name,
                       naula_session_token(subject->session, home->place.provider, home->place.host), &found, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK || found == 0 || found == home->place.number) {
        return NAULA_OK;
    }
    naula_place place = home->place;
    place.number = found;
    size_t index = 0;
    status = naula_resolver_add(subject, &place, NULL, &index);
    if (status == NAULA_REFUSED) {
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        at(subject, index)->known = 1;
        status = naula_resolver_read_home(subject, index);
    }
    return status;
}

naula_status naula_custody_find_named_sibling(resolver *subject, const naula_repo_file *file) {
    if (file == NULL || file->name == NULL) {
        return NAULA_OK;
    }
    size_t members = subject->admitted.count;
    for (size_t member = 0; member < members; member++) {
        size_t index = subject->admitted.members[member];
        const candidate *home = at(subject, index);
        if (!is_heard_by_number(home) || home->pending_account != NULL || home->repository.name == NULL ||
            naula_resolver_equals_ignoring_case(home->repository.name, file->name)) {
            continue;
        }
        naula_status status = know_named(subject, home, file->name);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return naula_custody_settle_contested(subject);
}
