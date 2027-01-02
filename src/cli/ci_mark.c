#include "ci_mark.h"

#include <string.h>

#include "cli.h"
#include "naula/home.h"
#include "naula/memory.h"
#include "naula/provider.h"

static naula_status read_place(naula_place *place, naula_refusal *refusal) {
    char *text = cli_environment("NAULA_CI_PLACE");
    if (text == NULL || text[0] == '\0') {
        naula_memory_release(text);
        naula_refuse_on_one_line(refusal, "ci-place-missing", "set NAULA_CI_PLACE to the repo's place, for example github:42",
                                 "the commit has to be marked, and nothing says where the repo is on its host");
        return NAULA_REFUSED;
    }
    naula_status status = naula_place_parse(text, place, refusal);
    naula_memory_release(text);
    return status;
}

static naula_status mark_with(const naula_provider *provider, const naula_place *place, const ci_texts *marks,
                              const char *commit, naula_refusal *refusal) {
    if (!naula_provider_marks_commits(provider)) {
        naula_refuse_on_one_line(refusal, "ci-no-marks", "take marks out of ci.json",
                                 "naula marks no commit on a host of %s", place->provider);
        return NAULA_REFUSED;
    }
    char *token = cli_environment("NAULA_CI_TOKEN");
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < marks->count; index++) {
        status = provider->mark_commit(provider->context, place->host, place->number, commit, marks->items[index], token,
                                       refusal);
    }
    if (token != NULL) {
        naula_overwrite(token, strlen(token));
    }
    naula_memory_release(token);
    return status;
}

static naula_status mark(const ci_texts *marks, const char *commit, naula_refusal *refusal) {
    naula_providers *providers = NULL;
    naula_place place = {.size = sizeof place};
    naula_status status = read_place(&place, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = cli_providers_open(&providers, refusal);
    const naula_provider *provider =
        status == NAULA_OK ? naula_providers_find(providers, place.provider, refusal) : NULL;
    if (status == NAULA_OK) {
        status = provider == NULL ? NAULA_REFUSED : mark_with(provider, &place, marks, commit, refusal);
    }
    naula_providers_close(providers);
    naula_place_release(&place);
    return status;
}

naula_status ci_mark_and_push(const ci_remote *remote, const ci_texts *marks, const char *commit, naula_refusal *refusal) {
    if (marks->count == 0) {
        return ci_remote_push(remote, commit, refusal);
    }
    char *held = cli_format("refs/promotion/%s", commit);
    naula_status status = held == NULL ? NAULA_OUT_OF_MEMORY : ci_remote_put(remote, commit, held, refusal);
    if (status == NAULA_OK) {
        status = mark(marks, commit, refusal);
        if (status == NAULA_OK) {
            status = ci_remote_push(remote, commit, refusal);
        }
        naula_refusal ignored = cli_fresh_refusal();
        ci_remote_put(remote, NULL, held, &ignored);
    }
    naula_memory_release(held);
    return status;
}
