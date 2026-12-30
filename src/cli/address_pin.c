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

static void say_passed_over(const naula_dependency *dependency, const char *address, const naula_refusal *why) {
    int lags = strcmp(why->code, "commit-not-on-home") == 0;
    cli_print_plain_format(stderr, "note: %s %s %.12s of %s", address,
                           lags ? "does not hold" : "did not answer for", dependency->commit,
                           cli_dependency_label(dependency));
    fputc('\n', stderr);
}

static naula_status refuse_unserved(const naula_dependency *dependency, naula_refusal *refusal) {
    naula_refuse(refusal, "pin-unserved", "run again once one of its addresses answers, or add one that holds the commit",
                 "no address of %s holds the commit it is pinned to, %s", cli_dependency_label(dependency),
                 dependency->commit);
    return NAULA_REFUSED;
}

naula_status address_pin_find(cli_context *context, const naula_dependency *dependency, char **url,
                              naula_refusal *refusal) {
    const naula_reference *reference = &dependency->reference;
    *url = NULL;
    for (size_t index = 0; index < reference->at_count; index++) {
        const char *address = reference->at[index].url;
        char *fetched = address == NULL ? NULL : address_fetch_url(address);
        naula_refusal why = cli_fresh_refusal();
        if (address == NULL) {
            continue;
        }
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
        say_passed_over(dependency, address, &why);
    }
    return refuse_unserved(dependency, refusal);
}

int address_pin_asks_number(const naula_dependency *dependency, const naula_refusal *refusal) {
    int is_numbered = 0;
    for (size_t index = 0; index < dependency->reference.at_count; index++) {
        is_numbered |= dependency->reference.at[index].kind == NAULA_HOME_PROVIDER;
    }
    return is_numbered && strcmp(refusal->code, "pin-unserved") == 0;
}
