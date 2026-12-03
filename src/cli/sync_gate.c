#include <stdio.h>
#include <string.h>

#include "naula/git.h"
#include "naula/memory.h"
#include "naula/org_change.h"
#include "sync_internal.h"

#define GATE_ORG_LIMIT 64

/**
 * One org the root holds, as the gate judged its declaring repo's true tip for this root. `applied_file` is the
 * declaring repo's file at the applied state of a pending org, and `held` the declaration the root works from while it
 * waits: the applied state's gated members beside the tip's ungated ones, or, where no applied state can be read, the
 * tip with every gated member emptied.
 */
typedef struct sync_gate_org {
    char id[80];
    char *name;
    char tip[65];
    char applied[65];
    int outcome;
    int unjudged;
    naula_repo_file applied_file;
    int applied_read;
    naula_org_declaration held;
    naula_org_declaration *held_suborgs;
    int has_held;
} sync_gate_org;

struct sync_gate {
    sync_gate_org orgs[GATE_ORG_LIMIT];
    size_t count;
    char *secrets;
    FILE *say;
};

naula_status sync_find_checkout(const char *root, const char *id_text, char **path) {
    *path = NULL;
    sync_model model;
    memset(&model, 0, sizeof model);
    naula_status status = sync_scan_checkouts(&model, root);
    for (size_t index = 0; status == NAULA_OK && *path == NULL && index < model.checkout_count; index++) {
        const naula_id *id = &model.checkouts[index].id;
        if (id->kind == NAULA_ID_GIT && strncmp(id_text, "git:", 4) == 0 && strcmp(id_text + 4, id->commit) == 0) {
            *path = naula_memory_duplicate_text(model.checkouts[index].path);
            status = *path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    sync_model_release(&model);
    return status == NAULA_OK && *path == NULL ? NAULA_NOT_FOUND : status;
}

static int is_accepted(const cli_context *context, const char *name) {
    for (size_t index = 0; name != NULL && index < context->arguments->accept_org_count; index++) {
        if (strcmp(context->arguments->accept_org[index], name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int git_succeeds(const char *repository, const char *const *arguments) {
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (cli_git(repository, arguments, &result, &ignored) != NAULA_OK) {
        return 0;
    }
    naula_run_result_release(&result);
    return 1;
}

/**
 * The gate's own bare repo of the declaring repo, `<cache>/org-gate/<hex>`, its working branch fetched from the home
 * serving the true tip: never a checkout the person works in, and present whether or not the root holds one.
 * `branch` answers the branch fetched, `development` where the home has one, else its default.
 */
static int fetch_into_gate(cli_context *context, const char *id, const naula_resolution *resolution, char **path,
                           char **branch) {
    *path = NULL;
    *branch = NULL;
#if defined(NAULA_TEST_HOOKS)
    char *unreachable = cli_environment("NAULA_TEST_GATE_UNREACHABLE");
    naula_memory_release(unreachable);
    if (unreachable != NULL) {
        return 0;
    }
#endif
    const naula_repository *serving = cli_serving_repository(resolution);
    if (serving == NULL || serving->clone_url == NULL || !cli_clone_url_is_allowed(serving->clone_url)) {
        return 0;
    }
    char below[100];
    snprintf(below, sizeof below, "org-gate/%s", id + 4);
    naula_refusal ignored = cli_fresh_refusal();
    *path = cli_join(context->cache_directory, below);
    if (*path == NULL || cli_make_folders(*path, &ignored) != NAULA_OK) {
        return 0;
    }
    const char *init[] = {"init", "--quiet", "--bare", NULL};
    if (!git_succeeds(*path, init)) {
        return 0;
    }
    const char *candidates[] = {"development", serving->default_branch};
    for (size_t index = 0; index < 2 && *branch == NULL; index++) {
        if (candidates[index] == NULL) {
            continue;
        }
        char refspec[300];
        snprintf(refspec, sizeof refspec, "+refs/heads/%s:refs/heads/%s", candidates[index], candidates[index]);
        const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", serving->clone_url, refspec, NULL};
        if (git_succeeds(*path, fetch)) {
            *branch = naula_memory_duplicate_text(candidates[index]);
        }
    }
    char object[80];
    snprintf(object, sizeof object, "%s^{commit}", resolution->true_tip);
    const char *exists[] = {"cat-file", "-e", object, NULL};
    return *branch != NULL && git_succeeds(*path, exists);
}

/** The declaring repo's file at the applied commit, which a pending org is held to. */
static void read_applied_file(const char *repository, sync_gate_org *org) {
    char object[100];
    snprintf(object, sizeof object, "%s:repo.json", org->applied);
    const char *show[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (org->applied[0] == '\0' || cli_git(repository, show, &result, &ignored) != NAULA_OK) {
        return;
    }
    memset(&org->applied_file, 0, sizeof org->applied_file);
    org->applied_file.size = sizeof org->applied_file;
    int parsed = naula_repo_file_parse((const uint8_t *)result.output, result.output_length, &org->applied_file,
                                       &ignored) == NAULA_OK;
    org->applied_read = parsed && org->applied_file.org != NULL;
    if (parsed && !org->applied_read) {
        naula_repo_file_release(&org->applied_file);
    }
    naula_run_result_release(&result);
}

static void print_outcome(FILE *say, const sync_gate_org *org, const naula_org_change *change) {
    if (change->outcome == NAULA_ORG_CHANGE_PENDING) {
        fprintf(say, "note org-change-pending: org %s: %s\n", org->name == NULL ? org->id : org->name,
                change->pending == NULL ? "" : change->pending);
    } else if (change->outcome == NAULA_ORG_CHANGE_SIGNED || change->outcome == NAULA_ORG_CHANGE_ACCEPTED ||
               change->outcome == NAULA_ORG_CHANGE_HOSTS_MATCH) {
        fprintf(say, "org %s: applying %s (%s)\n", org->name == NULL ? org->id : org->name, change->tip,
                change->outcome == NAULA_ORG_CHANGE_SIGNED     ? "signed"
                : change->outcome == NAULA_ORG_CHANGE_ACCEPTED ? "accepted"
                                                               : "hosts already match");
    }
}

static const naula_org_declaration *entry_named(const naula_org_declaration *org, const char *name) {
    for (size_t index = 0; org != NULL && name != NULL && index < org->suborg_count; index++) {
        if (org->suborgs[index].name != NULL && strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    return NULL;
}

/** Puts the members spec 7.6 leaves ungated, read at the tip, into `held`, whose gated members stay as they are. */
static void take_ungated(naula_org_declaration *held, const naula_org_declaration *tip) {
    held->project_names = tip == NULL ? NULL : tip->project_names;
    held->project_descriptions = tip == NULL ? NULL : tip->project_descriptions;
    held->project_count = tip == NULL ? 0 : tip->project_count;
    held->naming = tip == NULL ? NULL : tip->naming;
    held->incoming = tip == NULL ? NULL : tip->incoming;
    held->incoming_count = tip == NULL ? 0 : tip->incoming_count;
    held->incoming_accounts = tip == NULL ? NULL : tip->incoming_accounts;
    held->incoming_account_count = tip == NULL ? 0 : tip->incoming_account_count;
    held->registry_npm = tip == NULL ? NULL : tip->registry_npm;
    held->registry_maven = tip == NULL ? NULL : tip->registry_maven;
    held->members = tip == NULL ? NULL : tip->members;
    held->member_count = tip == NULL ? 0 : tip->member_count;
}

/** Empties every gated member, for an org whose applied state cannot be read: it holds nothing until it can. */
static void hold_nothing(naula_org_declaration *held) {
    held->account_count = 0;
    held->placement_count = 0;
    held->hold_count = 0;
    held->rules = NULL;
    held->rules_repo = NULL;
}

/**
 * The declaration a pending org is worked from (spec 7.6): `accounts`, placements, `hold`, `rules` and the sub-orgs'
 * gated members from the applied state; `members`, `naming`, `projects`, `registries` and `incoming` from the tip. The
 * shallow copies point into the tip's and the applied file's members, so only the arrays made here are released.
 */
static naula_status make_held(sync_gate_org *org, const naula_org_declaration *tip) {
    const naula_org_declaration *base = org->applied_read ? org->applied_file.org : tip;
    org->held = *base;
    take_ungated(&org->held, tip);
    if (!org->applied_read) {
        hold_nothing(&org->held);
    }
    if (base->suborg_count > 0) {
        org->held_suborgs = naula_memory_allocate(base->suborg_count * sizeof *org->held_suborgs);
        if (org->held_suborgs == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        for (size_t index = 0; index < base->suborg_count; index++) {
            org->held_suborgs[index] = base->suborgs[index];
            take_ungated(&org->held_suborgs[index], entry_named(tip, base->suborgs[index].name));
            if (!org->applied_read) {
                hold_nothing(&org->held_suborgs[index]);
            }
        }
    }
    org->held.suborgs = org->held_suborgs;
    org->has_held = 1;
    return NAULA_OK;
}

static sync_gate_org *judged(const sync_gate *gate, const char *id) {
    for (size_t index = 0; gate != NULL && id != NULL && index < gate->count; index++) {
        if (strcmp(gate->orgs[index].id, id) == 0) {
            return (sync_gate_org *)&gate->orgs[index];
        }
    }
    return NULL;
}

/**
 * Judges the org the declaring repo `id` declares, from its resolution. A repo the gate cannot fetch is held at nothing
 * and noted pending, never trusted. With `trust_first_use` an org this root has no applied state of is taken at its
 * tip, which the run then records (`naula init`, `naula hold`).
 */
static naula_status judge_resolution(cli_context *context, const sync_request *request, sync_gate *gate,
                                     const char *id, const naula_resolution *resolution, naula_refusal *refusal) {
    if (gate->count == GATE_ORG_LIMIT || judged(gate, id) != NULL || resolution->file.org == NULL) {
        return NAULA_OK;
    }
    sync_gate_org *org = &gate->orgs[gate->count];
    memset(org, 0, sizeof *org);
    snprintf(org->id, sizeof org->id, "%s", id);
    org->name = resolution->file.org->name == NULL ? NULL : naula_memory_duplicate_text(resolution->file.org->name);
    gate->count++;
    char *repository = NULL;
    char *branch = NULL;
    naula_status status = NAULA_OK;
    char applied[65] = "";
    naula_refusal ignored = cli_fresh_refusal();
    naula_org_applied_read(gate->secrets, request->root, id, applied, &ignored);
    int trusted = request->trust_first_use == SYNC_TRUST_NEW_ROOT ||
                  (request->trust_first_use == SYNC_TRUST_UNKNOWN_ORGS && applied[0] == '\0');
    if (trusted) {
        org->outcome = NAULA_ORG_CHANGE_CURRENT;
        org->unjudged = 1;
        snprintf(org->tip, sizeof org->tip, "%s", resolution->true_tip);
    } else if (fetch_into_gate(context, id, resolution, &repository, &branch)) {
        naula_org_change change;
        memset(&change, 0, sizeof change);
        change.size = sizeof change;
        change.root = request->root;
        change.tip_revision = resolution->true_tip;
        status = naula_org_change_applicable(repository, id, branch, gate->secrets, is_accepted(context, org->name),
                                             &change, refusal);
        if (status == NAULA_OK) {
            org->outcome = change.outcome;
            snprintf(org->tip, sizeof org->tip, "%s", change.tip);
            snprintf(org->applied, sizeof org->applied, "%s", change.applied);
            print_outcome(gate->say, org, &change);
            if (change.outcome == NAULA_ORG_CHANGE_PENDING) {
                read_applied_file(repository, org);
            }
        }
        naula_org_change_release(&change);
    } else {
        naula_refuse(refusal, "org-gate-unread", "run naula sync again once the declaring repo's homes answer",
                     "the declaring repo %s of org %s could not be fetched for the org change gate, so nothing of the "
                     "root is laid out or written this run",
                     id, org->name == NULL ? "?" : org->name);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && org->outcome == NAULA_ORG_CHANGE_PENDING) {
        status = make_held(org, resolution->file.org);
    }
    naula_memory_release(branch);
    naula_memory_release(repository);
    return status;
}

naula_status sync_gate_judge(cli_context *context, const sync_request *request, sync_gate *gate, const char *id,
                             const naula_resolution *resolution, naula_refusal *refusal) {
    return gate == NULL || id == NULL ? NAULA_OK
                                      : judge_resolution(context, request, gate, id, resolution, refusal);
}

static naula_status judge(cli_context *context, const sync_request *request, sync_gate *gate,
                          const naula_reference *reference, const naula_org_declaration **declaration,
                          naula_refusal *refusal) {
    *declaration = NULL;
    if (reference->id == NULL) {
        return NAULA_OK;
    }
    naula_resolution resolution;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = NAULA_OK;
    if (cli_resolve(context, reference, &resolution, &ignored) == NAULA_OK) {
        status = judge_resolution(context, request, gate, reference->id, &resolution, refusal);
        const sync_gate_org *org = judged(gate, reference->id);
        *declaration = org != NULL && org->has_held ? &org->held : NULL;
        if (*declaration == NULL && resolution.file.org != NULL) {
            const naula_org_declaration *tip = resolution.file.org;
            for (size_t index = 0; status == NAULA_OK && index < tip->hold_count; index++) {
                const naula_org_declaration *ignored_declaration = NULL;
                status = judge(context, request, gate, &tip->hold[index], &ignored_declaration, refusal);
            }
        }
    }
    naula_resolution_release(&resolution);
    if (status == NAULA_OK && *declaration != NULL) {
        for (size_t index = 0; index < (*declaration)->hold_count; index++) {
            const naula_org_declaration *ignored_declaration = NULL;
            status = judge(context, request, gate, &(*declaration)->hold[index], &ignored_declaration, refusal);
            if (status != NAULA_OK) {
                break;
            }
        }
    }
    return status;
}

naula_status sync_gate_open(cli_context *context, const sync_request *request, FILE *say, sync_gate **opened,
                            naula_refusal *refusal) {
    sync_gate *gate = naula_memory_allocate(sizeof *gate);
    *opened = gate;
    if (gate == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(gate, 0, sizeof *gate);
    gate->say = say;
    naula_status status = cli_open_secrets_place(&gate->secrets, refusal);
    const naula_root_file *root = &request->root_file;
    for (size_t index = 0; status == NAULA_OK && index <= root->added_count; index++) {
        const naula_org_declaration *declaration = NULL;
        status = judge(context, request, gate, index == 0 ? &root->top : &root->added[index - 1], &declaration,
                       refusal);
    }
    return status;
}

const naula_org_declaration *sync_gate_declaration(const sync_gate *gate, const char *declaring_id,
                                                   const naula_org_declaration *tip) {
    const sync_gate_org *org = judged(gate, declaring_id);
    return org != NULL && org->has_held ? &org->held : tip;
}

const naula_org_declaration *sync_gate_applied(const sync_gate *gate, const char *declaring_id, int *pending) {
    const sync_gate_org *org = judged(gate, declaring_id);
    *pending = org != NULL && org->outcome == NAULA_ORG_CHANGE_PENDING;
    return *pending && org->has_held ? &org->held : NULL;
}

int sync_gate_any_pending(const sync_gate *gate) {
    for (size_t index = 0; gate != NULL && index < gate->count; index++) {
        if (gate->orgs[index].outcome == NAULA_ORG_CHANGE_PENDING) {
            return 1;
        }
    }
    return 0;
}

naula_status sync_gate_record(const sync_gate *gate, const sync_request *request, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; gate != NULL && status == NAULA_OK && index < gate->count; index++) {
        const sync_gate_org *org = &gate->orgs[index];
        int applies = org->outcome != NAULA_ORG_CHANGE_PENDING && org->outcome != NAULA_ORG_CHANGE_CURRENT;
        if ((org->unjudged || applies) && org->tip[0] != 0) {
            status = naula_org_applied_record(gate->secrets, request->root, org->id, org->tip, refusal);
        }
        if (status == NAULA_OK && org->unjudged && org->tip[0] != 0) {
            fprintf(gate->say, "trust on first use: org %s applied at %s (%s)\n", org->name == NULL ? "?" : org->name,
                    org->tip, org->id);
        }
    }
    return status;
}

void sync_gate_release(sync_gate *gate) {
    for (size_t index = 0; gate != NULL && index < gate->count; index++) {
        naula_memory_release(gate->orgs[index].name);
        naula_memory_release(gate->orgs[index].held_suborgs);
        if (gate->orgs[index].applied_read) {
            naula_repo_file_release(&gate->orgs[index].applied_file);
        }
    }
    if (gate != NULL) {
        naula_memory_release(gate->secrets);
    }
    naula_memory_release(gate);
}
