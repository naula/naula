#include <string.h>

#include "helper.h"
#include "naula/memory.h"
#include "sync_internal.h"

static int needs_acceptance(const char *code) {
    return strcmp(code, "home-unaccepted") == 0 || strcmp(code, "transfer-source-unaccepted") == 0;
}

/** What the helper could not do after git has its answer is a warning: git's own transfer already succeeded. */
static void warn(const naula_refusal *refusal) {
    fprintf(stderr, "naula: warning %s: %s\n", refusal->code, refusal->detail);
    if (needs_acceptance(refusal->code)) {
        fputs("  fix: once you know that account is meant to hold the repo, run naula sync --accept-home <the home "
              "named above>\n",
              stderr);
    } else if (refusal->fix != NULL) {
        fprintf(stderr, "  fix: %s\n", refusal->fix);
    }
}

naula_status helper_open_request(const char *root, sync_request *request, naula_refusal *refusal) {
    memset(request, 0, sizeof *request);
    request->root_file.size = sizeof request->root_file;
    request->root = naula_memory_duplicate_text(root);
    naula_status status = request->root == NULL ? NAULA_OUT_OF_MEMORY
                                                : naula_root_file_read(root, &request->root_file, refusal);
    if (status != NAULA_OK) {
        sync_request_release(request);
    }
    return status;
}

/**
 * The hosts brought to the true version's repo.json with the rules naula sync uses: an account an org of the root
 * holds, or one an earlier run accepted, is written to; the helper accepts none itself, so anything else is a warning
 * naming the naula sync that would accept it. The org change gate runs first, as at every naula sync, and an org's
 * new applied state is recorded only once every move it asks for is carried.
 *
 * @implNote The fetches taken before the push are forgotten first: the gate would otherwise judge the tip the push
 * replaced as current and carry none of the moves the pushed version asks for.
 */
static void reconcile(helper *session, const char *root) {
    naula_refusal refusal = cli_fresh_refusal();
    sync_request request;
    sync_held *held = NULL;
    cli_history_forget_fetches(session->context.history);
    int opened = root != NULL && helper_open_request(root, &request, &refusal) == NAULA_OK;
    request.carries_org_changes = opened;
    sync_gate *gate = NULL;
    if (root != NULL && (!opened || sync_gate_open(&session->context, &request, stderr, &gate, &refusal) != NAULA_OK)) {
        warn(&refusal);
        fputs("naula: warning org-gate-unread: the org change gate could not judge the root's orgs, so the helper "
              "writes to no home\n",
              stderr);
        sync_gate_release(gate);
        if (opened) {
            sync_request_release(&request);
        }
        return;
    }
    int moves_carried = 1;
    if (opened) {
        request.gate = gate;
        int incomplete = 0;
        moves_carried = sync_org_moves(&session->context, &request, stderr, &incomplete, &refusal) == NAULA_OK;
        if (!moves_carried || incomplete) {
            fputs("naula: warning org-move-incomplete: an org move did not finish, so its org's applied state stays "
                  "where it was; run naula sync to resume it\n",
                  stderr);
        }
        if (moves_carried && sync_gate_accept_suborg_accounts(gate, &session->context) != NAULA_OK) {
            moves_carried = 0;
        }
        held = sync_held_gather(&session->context, &request);
    }
    size_t held_count = 0;
    const naula_home *homes = held == NULL ? NULL : sync_held_homes(held, &held_count);
    size_t named_count = 0;
    const naula_home *named = held == NULL ? NULL : sync_held_named(held, &named_count);
    naula_reconcile_report report;
    const char *repository = session->work_tree != NULL ? session->work_tree : session->git_dir;
    session->context.org_change_pending = sync_gate_any_pending(gate);
    session->context.gate = gate;
    if (cli_reconcile(&session->context, repository, homes, held_count, named, named_count, &report, &refusal) != NAULA_OK) {
        warn(&refusal);
    } else if (opened && moves_carried && sync_gate_record(gate, &request, 1, &refusal) != NAULA_OK) {
        warn(&refusal);
    }
    session->context.gate = NULL;
    session->context.org_change_pending = 0;
    sync_held_release(held);
    sync_gate_release(gate);
    if (opened) {
        sync_request_release(&request);
    }
}

/**
 * The root laid out again as the true versions' files say, moving no checkout since git works inside this one; a fetch of
 * an org's declaring repo also clones that org's missing repos.
 */
static void relink(helper *session, const char *root) {
    naula_refusal refusal = cli_fresh_refusal();
    sync_request request;
    if (helper_open_request(root, &request, &refusal) != NAULA_OK) {
        warn(&refusal);
        return;
    }
    const naula_org_declaration *org = session->resolved ? session->resolution.file.org : NULL;
    request.relink_only = 1;
    request.relink_org = org == NULL ? NULL : org->name;
    if (sync_run(&session->context, &request, &refusal) != NAULA_OK ||
        sync_refuse_unfinished(&request, &refusal) != NAULA_OK) {
        warn(&refusal);
    }
    sync_request_release(&request);
}

void helper_finish(helper *session) {
    if (!session->fetched && !session->pushed) {
        return;
    }
    naula_refusal refusal = cli_fresh_refusal();
    if (helper_open_context(session, &refusal) != NAULA_OK) {
        warn(&refusal);
        return;
    }
    char *root = NULL;
    if (session->work_tree != NULL && sync_find_root_above(session->work_tree, &root) == NAULA_OUT_OF_MEMORY) {
        fputs("naula: warning out-of-memory: the checkout was not relinked\n", stderr);
        return;
    }
    if (session->pushed_working_branch) {
        reconcile(session, root);
    }
    if (root != NULL) {
        relink(session, root);
    }
    naula_memory_release(root);
}
