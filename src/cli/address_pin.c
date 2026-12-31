#include "address_pin.h"

#include <string.h>

#include "git_address.h"
#include "naula/memory.h"

naula_status address_of_repository(const naula_repository *repository, char **address) {
    const char *url = repository->clone_url;
    *address = NULL;
#if defined(NAULA_TEST_HOOKS)
    if (url != NULL && strncmp(url, "file://", 7) == 0) {
        *address = cli_test_forge_address(repository->number);
        return NAULA_OK;
    }
#endif
    if (url == NULL || !git_address_is_plain(url)) {
        return NAULA_OK;
    }
    *address = naula_memory_duplicate_text(url);
    return *address == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

char *address_fetch_url(const char *address) {
#if defined(NAULA_TEST_HOOKS)
    return cli_test_forge_fetch_url(address);
#else
    return naula_memory_duplicate_text(address);
#endif
}

/** Whether the refusal is of the commit itself, which every other address would serve with the same bytes. */
static int is_of_the_commit(const naula_refusal *refusal) {
    return strcmp(refusal->code, "commit-not-in-id") == 0 || strcmp(refusal->code, "commit-invalid") == 0;
}

static int is_denied(const naula_refusal *why) {
    return strcmp(why->code, "commit-not-on-home") == 0;
}

static void say_passed_over(const naula_dependency *dependency, const char *address, const naula_refusal *why) {
    const char *answer = is_denied(why)                         ? "does not hold"
                         : strcmp(why->code, "offline") == 0 ? "was not asked, offline, for"
                                                             : "did not answer for";
    cli_print_plain_format(stderr, "note: %s %s %.12s of %s", address, answer, dependency->commit,
                           cli_dependency_label(dependency));
    fputc('\n', stderr);
}

static naula_status refuse_unserved(const naula_dependency *dependency, int is_silent, naula_refusal *refusal) {
    naula_refuse(refusal, is_silent ? "pin-unserved" : "pin-not-held",
                 is_silent ? "run again once every address answers, or add one that holds the commit"
                           : "pin a commit the repo has, or add an address that holds this one",
                 is_silent ? "no address of %s that answered holds the commit it is pinned to, %s"
                           : "every address of %s answered, and none holds the commit it is pinned to, %s",
                 cli_dependency_label(dependency), dependency->commit);
    return NAULA_REFUSED;
}

naula_status address_pin_find(cli_context *context, const naula_dependency *dependency, char **url,
                              naula_refusal *refusal) {
    const naula_reference *reference = &dependency->reference;
    int is_silent = 0;
    *url = NULL;
    for (size_t index = 0; index < reference->at_count; index++) {
        const char *address = reference->at[index].url;
        naula_refusal why = cli_fresh_refusal();
        if (address == NULL) {
            continue;
        }
        char *fetched = address_fetch_url(address);
        naula_status status = fetched == NULL ? NAULA_OUT_OF_MEMORY
                                              : cli_history_check_commit(context->history, fetched, dependency->commit,
                                                                         reference->id, &why);
        if (status == NAULA_OK) {
            *url = fetched;
            return NAULA_OK;
        }
        naula_memory_release(fetched);
        if (status == NAULA_OUT_OF_MEMORY || is_of_the_commit(&why)) {
            *refusal = why;
            return status;
        }
        is_silent |= !is_denied(&why);
        say_passed_over(dependency, address, &why);
    }
    return refuse_unserved(dependency, is_silent, refusal);
}

/** Whether what address_pin_find refused leaves the number to be asked where the repo is now. */
static int asks_number(const naula_dependency *dependency, const naula_refusal *refusal) {
    int is_numbered = 0;
    for (size_t index = 0; index < dependency->reference.at_count; index++) {
        is_numbered |= dependency->reference.at[index].kind == NAULA_HOME_PROVIDER;
    }
    return is_numbered && (strcmp(refusal->code, "pin-unserved") == 0 || strcmp(refusal->code, "pin-not-held") == 0);
}

naula_status address_pin_locate_at_home(cli_context *context, const naula_dependency *dependency, char **url,
                                        naula_refusal *refusal) {
    naula_resolution resolution;
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, &resolution, refusal);
    const naula_repository *serving = status == NAULA_OK ? cli_serving_repository(&resolution) : NULL;
    if (status == NAULA_OK && (resolution.state != NAULA_CURRENT || serving == NULL ||
                               !cli_clone_url_is_allowed(serving->clone_url))) {
        naula_refuse(refusal, "true-tip-unreadable", "run again once a home serving the true tip answers",
                     "%s has no home serving its true tip naula can fetch from in this run", cli_dependency_label(dependency));
        status = NAULA_UNREACHABLE;
    }
    if (status == NAULA_OK) {
        status = cli_history_check_commit(context->history, serving->clone_url, dependency->commit, dependency->reference.id,
                                          refusal);
        if (status != NAULA_OK) {
            cli_refusal_name(refusal, dependency);
        }
    }
    if (status == NAULA_OK) {
        *url = naula_memory_duplicate_text(serving->clone_url);
        status = *url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status != NAULA_OUT_OF_MEMORY) {
        cli_print_public_verdicts(&resolution);
    }
    naula_resolution_release(&resolution);
    return status;
}

naula_status address_pin_locate(cli_context *context, const naula_dependency *dependency, char **url,
                                naula_refusal *refusal) {
    naula_status status = address_pin_find(context, dependency, url, refusal);
    if (status != NAULA_OK && asks_number(dependency, refusal)) {
        *refusal = cli_fresh_refusal();
        status = address_pin_locate_at_home(context, dependency, url, refusal);
    }
    return status;
}
