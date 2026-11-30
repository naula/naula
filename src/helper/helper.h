#ifndef NAULA_HELPER_H
#define NAULA_HELPER_H

#include <stdio.h>

#include "cli.h"

struct sync_request;

#define HELPER_LINE_SIZE 4096
#define HELPER_BATCH_LIMIT 256

/** One ref the serving home holds, as `git ls-remote` printed it: its object, or the ref `target` it points at. */
typedef struct helper_ref {
    char *name;
    char object[65];
    char *target;
} helper_ref;

/**
 * One ref of a push: `force` for a leading `+`, `source` empty for a deletion. `answer` is the line git is given for
 * it, `ok <destination>` or `error <destination> <why>`.
 */
typedef struct helper_push_spec {
    char *source;
    char *destination;
    int force;
    char answer[1200];
} helper_push_spec;

/**
 * One run of the helper for one remote, `remote` its name or empty when git named it by its url alone. git reads its
 * answers from `protocol`; everything else naula prints goes to
 * standard error. `git_dir` is the repository git named, NULL outside one, and `work_tree` the checkout around it,
 * NULL for a bare one. `refs` is what the serving home held when git asked for the list.
 */
typedef struct helper {
    FILE *protocol;
    char id_hex[65];
    char remote[128];
    char *git_dir;
    char *work_tree;
    cli_arguments arguments;
    cli_context context;
    int context_open;
    naula_resolution resolution;
    int resolved;
    const char *url;
    helper_ref *refs;
    size_t ref_count;
    int fetched;
    int pushed;
    int pushed_working_branch;
} helper;

/** Reads git's commands from `input` until git ends the session; 0 when every one was answered. */
int helper_serve(helper *session, FILE *input);

/** Opens the context once, for every later call that reaches a host. */
naula_status helper_open_context(helper *session, naula_refusal *refusal);

/**
 * Resolves the id once from the remote's `naula-at`, else from the homes of the checkout's own repo.json, refusing
 * `no-homes-known` when neither names one; `url` is then the clone url of a home serving the true tip. No record the cache keeps for
 * another `at` is read, so another consumer's first contact with a copy never steers this checkout.
 */
naula_status helper_resolve(helper *session, naula_refusal *refusal);

/**
 * Whether git may be handed `name` as a ref: exactly `HEAD`, or a name starting with `refs/` that
 * `git check-ref-format --allow-onelevel` takes. Every name a remote advertises or git asks for is judged by it
 * before any git runs with it, so none can reach git as an option.
 */
int helper_ref_name_is_valid(const char *name);

/** Whether `text` is an object id: 40 or 64 lowercase hex. */
int helper_object_is_valid(const char *text);

/** Refuses `ref-name-invalid` for `name`, answering NAULA_REFUSED. */
naula_status helper_refuse_ref_name(const char *name, naula_refusal *refusal);

/** Prints a refusal as naula does, `naula: <code>: <detail>` and its fix, on standard error. */
void helper_print_refusal(const char *prefix, const naula_refusal *refusal);

/** Answers `list`: every ref the serving home holds and where its HEAD points, kept in `refs` for a push. */
naula_status helper_list(helper *session, naula_refusal *refusal);

/** Fetches the refs `names` names from the serving home into the repository, as git asked. */
naula_status helper_fetch(helper *session, char *const *names, size_t count, naula_refusal *refusal);

/** The commit the serving home held at `name` when git asked for the list, NULL when it held none. */
const char *helper_remote_object(const helper *session, const char *name);

/**
 * Pushes the specs to every admitted home it may write, once no admitted home holds a commit a pushed branch lacks
 * and the working branch among them passes its checks; fills each `answer`, `ok` once one home took it.
 */
void helper_push(helper *session, helper_push_spec *specs, size_t count);

/** Sends the specs to every admitted home a push goes to; a spec is `ok` once one took it, a home refusing is warned. */
void helper_send(helper *session, helper_push_spec *specs, size_t count);

/** Sends the specs to `url` with git, filling each `answer` from what git reports per ref. */
void helper_send_to(helper *session, const char *url, helper_push_spec *specs, size_t count);

/**
 * Refuses `fetch-first` while an admitted home holds, at `spec`'s destination, a commit its source does not contain,
 * as git refuses a non-fast-forward; a home not heard is warned `home-unheard` and never blocks the push (spec 11).
 */
naula_status helper_refuse_newer_homes(helper *session, const helper_push_spec *spec, naula_refusal *refusal);

/**
 * Refuses `move-pending` while a home's transfer is pending and the pushed version still asks for it, so no further
 * version is published from the old account; a version stating the old account again goes through (spec 7.2).
 */
naula_status helper_refuse_kept_move(const helper *session, const naula_repo_file *pushed, naula_refusal *refusal);

/** A request for the root at `root`, its `.naula.json` read; NAULA_OK leaves `request` for sync_request_release. */
naula_status helper_open_request(const char *root, struct sync_request *request, naula_refusal *refusal);

/** What runs once git ends the session: the reconciliation after a push of the working branch, then the relink. */
void helper_finish(helper *session);

/** Runs git in the repository and answers its output; a git that exits other than 0 is refused `git-failed`. */
naula_status helper_git(const helper *session, const char *const *arguments, naula_run_result *result,
                        naula_refusal *refusal);

void helper_release(helper *session);

#endif
