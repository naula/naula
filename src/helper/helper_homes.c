#include <string.h>

#include "helper.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "sync_internal.h"

static const naula_verdict *verdict_of(const naula_resolution *resolution, size_t home) {
    const naula_place *place = &resolution->homes[home];
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_place *heard = &resolution->verdicts[index].home;
        if (heard->kind == place->kind && heard->number == place->number && heard->kind == NAULA_HOME_PROVIDER &&
            strcmp(heard->provider, place->provider) == 0 &&
            naula_resolver_equals_ignoring_case(heard->host, place->host)) {
            return &resolution->verdicts[index];
        }
    }
    return NULL;
}

static void warn_home(const naula_place *home, const char *code, const char *detail) {
    char *text = naula_place_text(home);
    fprintf(stderr, "naula: warning %s: %s: %s\n", code, text == NULL ? "(home)" : text, detail);
    naula_memory_release(text);
}

/** The tip `url` serves at `destination`, empty when it has no such branch; NAULA_UNREACHABLE when it is not heard. */
static naula_status remote_tip(const helper *session, const char *url, const char *destination, char tip[65],
                               naula_refusal *refusal) {
    const char *arguments[] = {"ls-remote", "--end-of-options", url, destination, NULL};
    naula_run_result result;
    tip[0] = '\0';
    naula_status status = naula_git_run(session->git_dir, arguments, NULL, 0, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        naula_refuse(refusal, "home-unheard", "push again once the home answers", "%.300s", result.error);
        naula_run_result_release(&result);
        return NAULA_UNREACHABLE;
    }
    size_t length = strcspn(result.output, "\t\r\n");
    if (length < 65) {
        char object[65];
        snprintf(object, sizeof object, "%.*s", (int)length, result.output);
        snprintf(tip, 65, "%s", helper_object_is_valid(object) ? object : "");
    }
    naula_run_result_release(&result);
    return NAULA_OK;
}

/** Whether the repository holds `object` and `source` contains it. */
static naula_status source_holds(const helper *session, const char *source, const char *object, int *holds,
                                 naula_refusal *refusal) {
    char *present = cli_format("%s^{commit}", object);
    const char *exists[] = {"cat-file", "-e", present, NULL};
    naula_run_result result;
    memset(&result, 0, sizeof result);
    *holds = 0;
    naula_status status = present == NULL ? NAULA_OUT_OF_MEMORY
                                          : naula_git_run(session->git_dir, exists, NULL, 0, &result, refusal);
    naula_memory_release(present);
    if (status != NAULA_OK) {
        return status;
    }
    int held = result.exit_code == 0;
    naula_run_result_release(&result);
    return held ? naula_git_is_ancestor(session->git_dir, object, source, holds, refusal) : NAULA_OK;
}

naula_status helper_refuse_newer_homes(helper *session, const helper_push_spec *spec, naula_refusal *refusal) {
    const naula_resolution *resolution = &session->resolution;
    for (size_t index = 0; index < resolution->home_count; index++) {
        const char *url = resolution->repositories[index].clone_url;
        if (url == NULL || !cli_clone_url_is_allowed(url)) {
            continue;
        }
        char tip[65];
        naula_refusal heard = cli_fresh_refusal();
        naula_status status = remote_tip(session, url, spec->destination, tip, &heard);
        if (status == NAULA_UNREACHABLE || status == NAULA_TIMED_OUT) {
            warn_home(&resolution->homes[index], "home-unheard", "it was not heard, and the push goes on without it");
            continue;
        }
        int holds = tip[0] == '\0';
        if (status == NAULA_OK && !holds) {
            status = source_holds(session, spec->source, tip, &holds, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
        if (!holds) {
            char *text = naula_place_text(&resolution->homes[index]);
            naula_refuse(refusal, "fetch-first", "fetch, merge what the home holds, and push again",
                         "%s holds %s at %s, which the pushed branch does not contain; nothing was sent",
                         text == NULL ? "a home" : text, tip, spec->destination);
            naula_memory_release(text);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

naula_status helper_refuse_kept_move(const helper *session, const naula_repo_file *pushed, naula_refusal *refusal) {
    const naula_resolution *resolution = &session->resolution;
    for (size_t index = 0; index < resolution->home_count; index++) {
        const naula_verdict *verdict = verdict_of(resolution, index);
        const char *account = resolution->repositories[index].account;
        if (verdict == NULL || strcmp(verdict->code, "move-pending") != 0 || account == NULL) {
            continue;
        }
        const naula_place *place = &resolution->homes[index];
        int keeps_move = 1;
        for (size_t entry = 0; pushed != NULL && entry < pushed->home_count; entry++) {
            const naula_home *home = &pushed->homes[entry];
            keeps_move &= !(home->kind == NAULA_HOME_PROVIDER && strcmp(home->provider, place->provider) == 0 &&
                            naula_resolver_equals_ignoring_case(home->host, place->host) &&
                            naula_resolver_equals_ignoring_case(home->account, account));
        }
        if (keeps_move) {
            naula_refuse(refusal, "move-pending",
                         "let the transfer land first, or push a version that states the old account again",
                         "%s is still under account %s while the true version moves it: %s; a further version "
                         "from the old account is not sent",
                         account, account, verdict->detail);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static int same_account(const naula_home *held, const naula_place *place, const char *account) {
    return held->kind == NAULA_HOME_PROVIDER && strcmp(held->provider, place->provider) == 0 &&
           naula_resolver_equals_ignoring_case(held->host, place->host) &&
           naula_resolver_equals_ignoring_case(held->account, account);
}

/**
 * The admitted homes a push goes to: the one the helper fetched from, which serves the true tip, and every other
 * admitted home in an account an org of the root holds. One elsewhere is written only by naula sync once a run
 * accepts it, so the helper names it and leaves it.
 */
static size_t push_targets(helper *session, size_t *targets) {
    const naula_resolution *resolution = &session->resolution;
    char *root = NULL;
    sync_request request;
    sync_held *held = NULL;
    naula_refusal ignored = cli_fresh_refusal();
    int opened = session->work_tree != NULL && sync_find_root_above(session->work_tree, &root) == NAULA_OK &&
                 root != NULL && helper_open_request(root, &request, &ignored) == NAULA_OK;
    sync_gate *gate = NULL;
    int judged = opened && sync_gate_open(&session->context, &request, stderr, &gate, &ignored) == NAULA_OK;
    if (opened && !judged) {
        fprintf(stderr, "naula: warning %s: %s\n  the push goes to the home it was fetched from alone, since the org "
                        "change gate could not judge the root's orgs\n",
                ignored.code, ignored.detail);
    }
    if (judged) {
        request.gate = gate;
        held = sync_held_gather(&session->context, &request);
    }
    size_t held_count = 0;
    const naula_home *homes = held == NULL ? NULL : sync_held_homes(held, &held_count);
    size_t count = 0;
    for (size_t index = 0; index < resolution->home_count; index++) {
        const char *url = resolution->repositories[index].clone_url;
        const char *account = resolution->repositories[index].account;
        if (url == NULL || !cli_clone_url_is_allowed(url)) {
            continue;
        }
        int allowed = strcmp(url, session->url) == 0;
        for (size_t entry = 0; !allowed && account != NULL && entry < held_count; entry++) {
            allowed = same_account(&homes[entry], &resolution->homes[index], account);
        }
        if (allowed) {
            targets[count++] = index;
        } else {
            warn_home(&resolution->homes[index], "home-unaccepted",
                      "it is in an account no org of the root holds; naula sync --accept-home writes to it");
        }
    }
    sync_held_release(held);
    sync_gate_release(gate);
    if (opened) {
        sync_request_release(&request);
    }
    naula_memory_release(root);
    return count;
}

void helper_send(helper *session, helper_push_spec *specs, size_t count) {
    size_t *targets = naula_memory_allocate((session->resolution.home_count + 1) * sizeof *targets);
    helper_push_spec *attempt = naula_memory_allocate((count + 1) * sizeof *attempt);
    size_t target_count = targets == NULL || attempt == NULL ? 0 : push_targets(session, targets);
    for (size_t index = 0; index < count; index++) {
        specs[index].answer[0] = '\0';
    }
    for (size_t target = 0; target < target_count; target++) {
        size_t home = targets[target];
        memcpy(attempt, specs, count * sizeof *attempt);
        for (size_t index = 0; index < count; index++) {
            attempt[index].answer[0] = '\0';
        }
        helper_send_to(session, session->resolution.repositories[home].clone_url, attempt, count);
        for (size_t index = 0; index < count; index++) {
            int took = strncmp(attempt[index].answer, "ok ", 3) == 0;
            if (took || specs[index].answer[0] == '\0') {
                memcpy(specs[index].answer, attempt[index].answer, sizeof specs[index].answer);
            }
            if (!took) {
                warn_home(&session->resolution.homes[home], "push-failed", attempt[index].answer);
            }
        }
    }
    for (size_t index = 0; index < count; index++) {
        if (specs[index].answer[0] == '\0') {
            snprintf(specs[index].answer, sizeof specs[index].answer, "error %s no admitted home took it",
                     specs[index].destination);
        }
    }
    naula_memory_release(targets);
    naula_memory_release(attempt);
    session->pushed = 1;
}
