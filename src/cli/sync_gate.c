#include <stdio.h>
#include <string.h>

#include "naula/git.h"
#include "naula/memory.h"
#include "naula/org_change.h"
#include "sync_internal.h"

#define GATE_ORG_LIMIT 64

/** One org held by reference, as the gate judged its declaring repo's true tip for this root. */
typedef struct sync_gate_org {
    char id[80];
    char *name;
    char tip[65];
    char applied[65];
    int outcome;
    naula_repo_file applied_file;
    int applied_read;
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

/** Brings the true tip into the checkout's object store, touching no branch: the gate reads it by its id. */
static int fetch_true_tip(const char *checkout, const naula_resolution *resolution, const char *branch) {
    const naula_repository *serving = cli_serving_repository(resolution);
    if (serving == NULL || serving->clone_url == NULL || !cli_clone_url_is_allowed(serving->clone_url)) {
        return 0;
    }
    char refspec[300];
    snprintf(refspec, sizeof refspec, "refs/heads/%s", branch);
    const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", serving->clone_url, refspec, NULL};
    char object[80];
    snprintf(object, sizeof object, "%s^{commit}", resolution->true_tip);
    const char *exists[] = {"cat-file", "-e", object, NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (cli_git(checkout, fetch, &result, &ignored) == NAULA_OK) {
        naula_run_result_release(&result);
    }
    int present = cli_git(checkout, exists, &result, &ignored) == NAULA_OK;
    if (present) {
        naula_run_result_release(&result);
    }
    return present;
}

/** The declaring repo's file at the applied commit, which a pending org is held to. */
static void read_applied_file(const char *checkout, sync_gate_org *org) {
    char object[100];
    snprintf(object, sizeof object, "%s:repo.json", org->applied);
    const char *show[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (org->applied[0] == '\0' || cli_git(checkout, show, &result, &ignored) != NAULA_OK) {
        return;
    }
    memset(&org->applied_file, 0, sizeof org->applied_file);
    org->applied_file.size = sizeof org->applied_file;
    org->applied_read = naula_repo_file_parse((const uint8_t *)result.output, result.output_length,
                                              &org->applied_file, &ignored) == NAULA_OK;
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

/** Judges one org; an org whose declaring repo the root does not hold a checkout of yet is left unjudged. */
static naula_status judge(cli_context *context, const sync_request *request, sync_gate *gate,
                          const naula_reference *reference, naula_refusal *refusal) {
    if (gate->count == GATE_ORG_LIMIT || reference->id == NULL) {
        return NAULA_OK;
    }
    naula_resolution resolution;
    naula_refusal ignored = cli_fresh_refusal();
    if (cli_resolve(context, reference, &resolution, &ignored) != NAULA_OK) {
        naula_resolution_release(&resolution);
        return NAULA_OK;
    }
    sync_gate_org *org = &gate->orgs[gate->count];
    memset(org, 0, sizeof *org);
    snprintf(org->id, sizeof org->id, "%s", reference->id);
    org->name = resolution.file.org == NULL || resolution.file.org->name == NULL
                    ? NULL
                    : naula_memory_duplicate_text(resolution.file.org->name);
    char *checkout = NULL;
    char *branch = NULL;
    int kept = 0;
    naula_status status = sync_find_checkout(request->root, reference->id, &checkout);
    if (status == NAULA_OK) {
        status = cli_working_branch(checkout, &branch, &ignored);
    }
    if (status == NAULA_OK && fetch_true_tip(checkout, &resolution, branch)) {
        naula_org_change change;
        memset(&change, 0, sizeof change);
        change.size = sizeof change;
        change.root = request->root;
        change.tip_revision = resolution.true_tip;
        status = naula_org_change_applicable(checkout, reference->id, branch, gate->secrets,
                                             is_accepted(context, org->name), &change, refusal);
        if (status == NAULA_OK) {
            org->outcome = change.outcome;
            snprintf(org->tip, sizeof org->tip, "%s", change.tip);
            snprintf(org->applied, sizeof org->applied, "%s", change.applied);
            print_outcome(gate->say, org, &change);
            if (change.outcome == NAULA_ORG_CHANGE_PENDING) {
                read_applied_file(checkout, org);
            }
            gate->count++;
            kept = 1;
        }
        naula_org_change_release(&change);
    } else if (status == NAULA_NOT_FOUND || status == NAULA_REFUSED) {
        status = NAULA_OK;
    }
    if (!kept) {
        naula_memory_release(org->name);
        if (org->applied_read) {
            naula_repo_file_release(&org->applied_file);
        }
    }
    naula_memory_release(branch);
    naula_memory_release(checkout);
    naula_resolution_release(&resolution);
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
        status = judge(context, request, gate, index == 0 ? &root->top : &root->added[index - 1], refusal);
    }
    naula_resolution top;
    memset(&top, 0, sizeof top);
    top.size = sizeof top;
    naula_refusal ignored = cli_fresh_refusal();
    if (status == NAULA_OK && cli_resolve(context, &root->top, &top, &ignored) == NAULA_OK) {
        const naula_org_declaration *declaration = top.file.org;
        for (size_t index = 0; status == NAULA_OK && declaration != NULL && index < declaration->hold_count; index++) {
            status = judge(context, request, gate, &declaration->hold[index], refusal);
        }
    }
    naula_resolution_release(&top);
    return status;
}

const naula_org_declaration *sync_gate_applied(const sync_gate *gate, const char *declaring_id, int *pending) {
    *pending = 0;
    for (size_t index = 0; gate != NULL && declaring_id != NULL && index < gate->count; index++) {
        const sync_gate_org *org = &gate->orgs[index];
        if (strcmp(org->id, declaring_id) == 0 && org->outcome == NAULA_ORG_CHANGE_PENDING) {
            *pending = 1;
            return org->applied_read ? org->applied_file.org : NULL;
        }
    }
    return NULL;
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
        if (org->outcome != NAULA_ORG_CHANGE_PENDING && org->outcome != NAULA_ORG_CHANGE_CURRENT) {
            status = naula_org_applied_record(gate->secrets, request->root, org->id, org->tip, refusal);
        }
    }
    return status;
}

void sync_gate_release(sync_gate *gate) {
    for (size_t index = 0; gate != NULL && index < gate->count; index++) {
        naula_memory_release(gate->orgs[index].name);
        if (gate->orgs[index].applied_read) {
            naula_repo_file_release(&gate->orgs[index].applied_file);
        }
    }
    if (gate != NULL) {
        naula_memory_release(gate->secrets);
    }
    naula_memory_release(gate);
}
