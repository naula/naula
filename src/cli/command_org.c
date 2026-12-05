#include <stdio.h>
#include <string.h>

#include "naula/git.h"
#include "naula/memory.h"
#include "naula/org_change.h"
#include "naula/repo_file.h"
#include "repo_file_internal.h"
#include "sync_internal.h"

static const char *const ORG_COMMIT_FIX =
    "change only the org member of the declaring repo's repo.json, then run naula org commit <org>";

static naula_status find_checkout(const char *root, const char *id_text, char **path, naula_refusal *refusal) {
    naula_status status = sync_find_checkout(root, id_text, path);
    if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "org-checkout-missing", "run naula sync so the root holds the org's declaring repo",
                     "the root holds no checkout of the declaring repo %s", id_text);
        return NAULA_REFUSED;
    }
    return status;
}

static naula_status read_head_file(const char *checkout, naula_repo_file *file, naula_refusal *refusal) {
    const char *arguments[] = {"show", "HEAD:repo.json", NULL};
    naula_run_result result;
    naula_status status = cli_git(checkout, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    status = naula_repo_file_parse((const uint8_t *)result.output, result.output_length, file, refusal);
    naula_run_result_release(&result);
    return status;
}

/** The file written with its `org` member left out, so two files compare on everything else. */
static naula_status written_without_org(naula_repo_file *file, char **text, size_t *length) {
    naula_org_declaration *org = file->org;
    file->org = NULL;
    naula_status status = naula_repo_file_write(file, text, length);
    file->org = org;
    return status;
}

/** Refuses a working tree whose repo.json changes anything but `org` against HEAD, or changes nothing. */
static naula_status refuse_outside_org(const char *checkout, naula_repo_file *working, naula_refusal *refusal) {
    naula_repo_file head;
    naula_status status = read_head_file(checkout, &head, refusal);
    int head_read = status == NAULA_OK;
    char *head_text = NULL;
    char *working_text = NULL;
    size_t head_length = 0;
    size_t working_length = 0;
    if (status == NAULA_OK) {
        status = written_without_org(&head, &head_text, &head_length);
    }
    if (status == NAULA_OK) {
        status = written_without_org(working, &working_text, &working_length);
    }
    if (status == NAULA_OK && (head_length != working_length || memcmp(head_text, working_text, head_length) != 0)) {
        naula_refuse(refusal, "org-commit-outside-org", ORG_COMMIT_FIX,
                     "the declaring repo's repo.json changes more than its org member");
        status = NAULA_REFUSED;
    }
    naula_memory_release(head_text);
    naula_memory_release(working_text);
    if (head_read) {
        naula_repo_file_release(&head);
    }
    return status;
}

static naula_org_declaration *suborg_named(naula_org_declaration *org, const char *name) {
    for (size_t index = 0; org != NULL && index < org->suborg_count; index++) {
        if (org->suborgs[index].name != NULL && strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    return NULL;
}

/** Adds `id` to the `members` of the sub-org `suborg`, `added` 0 when the list names it already. */
static naula_status add_member(naula_repo_file *file, const char *suborg, const char *id, int *added,
                               naula_refusal *refusal) {
    *added = 0;
    naula_org_declaration *entry = suborg_named(file->org, suborg);
    if (entry == NULL) {
        naula_refuse(refusal, "suborg-unknown", "name a sub-org the org's suborgs member declares",
                     "the org declares no sub-org %s", suborg);
        return NAULA_REFUSED;
    }
    for (size_t index = 0; index < entry->member_count; index++) {
        if (strcmp(entry->members[index], id) == 0) {
            return NAULA_OK;
        }
    }
    char **grown = naula_memory_reallocate(entry->members, (entry->member_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    entry->members = grown;
    entry->members[entry->member_count] = naula_memory_duplicate_text(id);
    if (entry->members[entry->member_count] == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    entry->member_count++;
    *added = 1;
    return NAULA_OK;
}

/** Refuses `org-commit-off-branch` unless the declaring repo has its working branch checked out, into `branch`. */
static naula_status refuse_off_branch(const char *checkout, char **branch, naula_refusal *refusal) {
    naula_status status = cli_working_branch(checkout, branch, refusal);
    char *current = NULL;
    if (status == NAULA_OK) {
        const char *arguments[] = {"symbolic-ref", "--quiet", "--short", "HEAD", NULL};
        naula_run_result result;
        status = cli_git(checkout, arguments, &result, refusal);
        if (status == NAULA_OK) {
            result.output[strcspn(result.output, "\r\n")] = '\0';
            current = naula_memory_duplicate_text(result.output);
            naula_run_result_release(&result);
            status = current == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    if (status == NAULA_OK && strcmp(current, *branch) != 0) {
        naula_refuse(refusal, "org-commit-off-branch", "check out the declaring repo's working branch first",
                     "the declaring repo has %s checked out, and its working branch is %s", current, *branch);
        status = NAULA_REFUSED;
    }
    naula_memory_release(current);
    if (status != NAULA_OK) {
        naula_memory_release(*branch);
        *branch = NULL;
    }
    return status;
}

static const char *const SIGNING_FIX =
    "set up git commit signing (user.signingkey, gpg.format) for the declaring repo, then run again";

/**
 * Commits repo.json alone onto the working branch, carrying the one trailer spec 7.6 accepts: naula writes `Naula-Org`
 * here and nowhere else. `sign` signs it with his own git signing configuration; unsigned, git is told not to sign.
 */
static naula_status commit_declaration(const char *checkout, const char *id_text, const char *subject, int sign,
                                       naula_refusal *refusal) {
    char *branch = NULL;
    naula_status status = refuse_off_branch(checkout, &branch, refusal);
    char *trailer = status == NAULA_OK ? cli_format("Naula-Org: %s %s", id_text, branch) : NULL;
    if (status == NAULA_OK && trailer == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        const char *arguments[] = {"commit", "--quiet", sign ? "-S" : "--no-gpg-sign", "-m", subject, "-m", trailer,
                                   "--", "repo.json", NULL};
        naula_run_result result;
        status = cli_git(checkout, arguments, &result, refusal);
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
            printf("committed %s to the declaring repo, %s, on %s; push it to apply it\n", subject,
                   sign ? "signed" : "unsigned", branch);
        } else if (status == NAULA_REFUSED && sign) {
            refusal->fix = SIGNING_FIX;
        }
    }
    naula_memory_release(trailer);
    naula_memory_release(branch);
    return status;
}

/**
 * Whether a members commit is signed. `members` is ungated (spec 7.6), so it needs no signature to apply, and it is
 * signed only where the signers list names a key, as his own setup that signs every org change.
 */
static naula_status members_are_signed(int *sign, naula_refusal *refusal) {
    *sign = 0;
    char *secrets = cli_secrets_place();
    if (secrets == NULL) {
        return NAULA_OK;
    }
    size_t keys = 0;
    naula_status status = naula_org_signers_listed(secrets, &keys, refusal);
    naula_memory_release(secrets);
    *sign = keys > 0;
    return status;
}

/** Signs a throwaway commit object, which no ref names, so a key git cannot use is refused before anything is made. */
static naula_status refuse_unsignable(const char *checkout, naula_refusal *refusal) {
    const char *arguments[] = {"commit-tree", "-S", "-m", "naula signing probe", "HEAD^{tree}", NULL};
    naula_run_result result;
    naula_status status = cli_git(checkout, arguments, &result, refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    } else if (status == NAULA_REFUSED) {
        char detail[sizeof refusal->detail];
        snprintf(detail, sizeof detail, "%s", refusal->detail);
        naula_refuse(refusal, "org-commit-unsignable", SIGNING_FIX,
                     "the signers list names a key, so the members commit is signed, and git cannot sign: %s", detail);
    }
    return status;
}

static int git_answers_zero(const char *checkout, const char *const *arguments) {
    naula_run_result result;
    memset(&result, 0, sizeof result);
    result.size = sizeof result;
    naula_refusal ignored = cli_fresh_refusal();
    if (naula_git_run(checkout, arguments, NULL, 0, &result, &ignored) != NAULA_OK) {
        return 0;
    }
    int zero = result.exit_code == 0;
    naula_run_result_release(&result);
    return zero;
}

/**
 * A members commit signs one id added to one list and nothing else, so the declaring repo's repo.json must equal HEAD's
 * and nothing may be staged before naula adds the id.
 */
static naula_status refuse_unclean(const char *checkout, naula_refusal *refusal) {
    const char *file_unchanged[] = {"diff", "--quiet", "HEAD", "--", "repo.json", NULL};
    const char *nothing_staged[] = {"diff", "--cached", "--quiet", NULL};
    if (git_answers_zero(checkout, file_unchanged) && git_answers_zero(checkout, nothing_staged)) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "org-commit-unclean",
                 "commit or undo the other changes in the declaring repo first; a members commit signs only the id",
                 "the declaring repo's checkout %s holds changes besides the id naula would add", checkout);
    return NAULA_REFUSED;
}

naula_status cli_org_commit_ready(const char *root, const char *declaring_id, const char *suborg,
                                  naula_refusal *refusal) {
    char *checkout = NULL;
    naula_status status = find_checkout(root, declaring_id, &checkout, refusal);
    if (status == NAULA_OK) {
        status = refuse_unclean(checkout, refusal);
    }
    naula_repo_file working;
    memset(&working, 0, sizeof working);
    working.size = sizeof working;
    int read = 0;
    if (status == NAULA_OK) {
        status = cli_read_repo_file(checkout, &working, refusal);
        read = status == NAULA_OK;
    }
    if (status == NAULA_OK && suborg_named(working.org, suborg) == NULL) {
        naula_refuse(refusal, "suborg-unknown", "name a sub-org the org's suborgs member declares",
                     "the org declares no sub-org %s", suborg);
        status = NAULA_REFUSED;
    }
    char *branch = NULL;
    if (status == NAULA_OK) {
        status = refuse_off_branch(checkout, &branch, refusal);
    }
    int sign = 0;
    if (status == NAULA_OK) {
        status = members_are_signed(&sign, refusal);
    }
    if (status == NAULA_OK && sign) {
        status = refuse_unsignable(checkout, refusal);
    }
    if (read) {
        naula_repo_file_release(&working);
    }
    naula_memory_release(branch);
    naula_memory_release(checkout);
    return status;
}

/** Puts back the declaring repo's repo.json, clean before naula added the id, when the members commit failed. */
static void restore_declaration(const char *checkout) {
    const char *arguments[] = {"checkout", "--quiet", "HEAD", "--", "repo.json", NULL};
    naula_run_result result;
    memset(&result, 0, sizeof result);
    result.size = sizeof result;
    naula_refusal ignored = cli_fresh_refusal();
    if (naula_git_run(checkout, arguments, NULL, 0, &result, &ignored) == NAULA_OK) {
        naula_run_result_release(&result);
    }
}

naula_status cli_org_commit(const char *root, const char *declaring_id, const char *org_name, const char *suborg,
                            const char *member_id, naula_refusal *refusal) {
    char *checkout = NULL;
    naula_status status = find_checkout(root, declaring_id, &checkout, refusal);
    naula_repo_file working;
    memset(&working, 0, sizeof working);
    working.size = sizeof working;
    int read = 0;
    if (status == NAULA_OK) {
        status = cli_read_repo_file(checkout, &working, refusal);
        read = status == NAULA_OK;
    }
    char *subject = NULL;
    if (status == NAULA_OK && member_id != NULL) {
        status = refuse_unclean(checkout, refusal);
    }
    if (status == NAULA_OK && member_id != NULL) {
        int added = 0;
        status = add_member(&working, suborg, member_id, &added, refusal);
        int changed = 0;
        if (status == NAULA_OK && added) {
            status = cli_write_repo_file(checkout, &working, &changed, refusal);
        }
        subject = cli_format("chore(org): list %s among %s's members", member_id, suborg);
    } else if (status == NAULA_OK) {
        subject = cli_format("chore(org): change %s's declaration", org_name);
    }
    if (status == NAULA_OK && subject == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        status = refuse_outside_org(checkout, &working, refusal);
    }
    if (status == NAULA_OK) {
        const char *arguments[] = {"diff", "--quiet", "HEAD", "--", "repo.json", NULL};
        naula_run_result result;
        memset(&result, 0, sizeof result);
        result.size = sizeof result;
        status = naula_git_run(checkout, arguments, NULL, 0, &result, refusal);
        int unchanged = status == NAULA_OK && result.exit_code == 0;
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
        }
        if (unchanged) {
            printf("the declaring repo of %s already says this; nothing to commit\n", org_name);
        } else if (status == NAULA_OK) {
            int sign = 1;
            if (member_id != NULL) {
                status = members_are_signed(&sign, refusal);
            }
            if (status == NAULA_OK) {
                status = commit_declaration(checkout, declaring_id, subject, sign, refusal);
            }
            if (status != NAULA_OK && member_id != NULL) {
                restore_declaration(checkout);
            }
        }
    }
    if (read) {
        naula_repo_file_release(&working);
    }
    naula_memory_release(subject);
    naula_memory_release(checkout);
    return status;
}

/** The declaring repo the root holds for the org `name`, by reference: the top org or one `hold` added. */
static naula_status declaring_reference(cli_context *context, const sync_request *request, const char *name,
                                        const naula_reference **found, naula_refusal *refusal) {
    *found = NULL;
    const naula_root_file *root = &request->root_file;
    for (size_t index = 0; index <= root->added_count && *found == NULL; index++) {
        const naula_reference *reference = index == 0 ? &root->top : &root->added[index - 1];
        naula_resolution resolution;
        naula_refusal ignored = cli_fresh_refusal();
        naula_status status = cli_resolve(context, reference, &resolution, &ignored);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status == NAULA_OK && resolution.file.org != NULL && resolution.file.org->name != NULL &&
            strcmp(resolution.file.org->name, name) == 0 && reference->id != NULL) {
            *found = reference;
        }
        naula_resolution_release(&resolution);
    }
    if (*found == NULL) {
        naula_refuse(refusal, "org-not-held", "name an org this root holds by its own declaring repo",
                     "this root holds no org named %s by reference", name);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

/** `naula org commit <org> [<sub-org> <id>]`: spec 7.6, the only writer of the `Naula-Org` trailer. */
int cli_command_org(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("org", count, values, CLI_ALLOW_ROOT, 2, 4, &arguments)) {
        return CLI_USAGE;
    }
    if (strcmp(arguments.positional[0], "commit") != 0 || arguments.positional_count == 3) {
        return cli_usage_error("org", "takes commit <org>, or commit <org> <sub-org> <id>");
    }
    const char *member = arguments.positional_count == 4 ? arguments.positional[3] : NULL;
    if (member != NULL && !repo_file_is_org_reference_id(member)) {
        return cli_usage_error("org", "names %s, which is not a repo's git id", member);
    }
    cli_context context;
    sync_request request;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = sync_open_root(&arguments, &context, &request, &refusal);
    if (status != NAULA_OK) {
        return cli_refused(status, &refusal);
    }
    const naula_reference *declaring = NULL;
    status = declaring_reference(&context, &request, arguments.positional[1], &declaring, &refusal);
    if (status == NAULA_OK) {
        status = cli_org_commit(request.root, declaring->id, arguments.positional[1],
                                member == NULL ? NULL : arguments.positional[2], member, &refusal);
    }
    sync_request_release(&request);
    cli_context_close(&context);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
