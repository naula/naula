#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "naula/git.h"
#include "naula/memory.h"

static const char *const UNREAD_FIX = "run the check again once the place answers";
static const char *const FORK_FIX = "push the fork to a new place; a home of the original keeps the original's id";

static void fork_unverifiable(check_run *run, const char *why) {
    check_add(&run->findings, CHECK_ERROR, "fork-unverifiable", UNREAD_FIX,
              "whether the stated id %s may be taken could not be judged: %s", run->file.id, why);
}

/** Condition 1 of spec 5.2: the stated id is a commit on HEAD's first-parent line that is not the root. */
static int stated_id_is_on_the_line(check_run *run) {
    naula_id id;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_git_repository_id(run->repository, "HEAD", run->file.id, &id, &refusal);
    if (status != NAULA_OK) {
        check_add_refusal(&run->findings, status, &refusal);
        return 0;
    }
    naula_id_release(&id);
    return 1;
}

static int names_home_number(cli_context *context, const check_run *run, const naula_repo_file *file) {
    for (size_t index = 0; index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER && strcmp(home->provider, run->home.provider) == 0 &&
            check_find_number(context, home, file->name) == run->home.number) {
            return 1;
        }
    }
    return 0;
}

/**
 * Whether a version a witness serves on the true tip's first-parent line states an account `--home`'s number answers
 * for; -1 when the witness or one of its versions could not be read, which decides nothing.
 */
static int witness_admitted_home(cli_context *context, const check_run *run, const naula_place *witness,
                                 const char *tip) {
    char *commits = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    if (cli_history_versions(context->history, witness, tip, &commits, &refusal) != NAULA_OK) {
        return -1;
    }
    const naula_history *reader = cli_history_reader(context->history);
    int admitted = 0;
    for (const char *line = commits; line != NULL && *line != '\0' && admitted == 0;) {
        size_t length = strcspn(line, "\r\n");
        char commit[65];
        snprintf(commit, sizeof commit, "%.*s", (int)(length < 64 ? length : 64), line);
        line += length;
        line += strspn(line, "\r\n");
        uint8_t *bytes = NULL;
        size_t size = 0;
        naula_refusal read = cli_fresh_refusal();
        naula_status status = reader->read_file(reader->context, witness, commit, "repo.json", &bytes, &size, &read);
        if (status == NAULA_REFUSED && strcmp(read.code, "missing_file_or_ref") == 0) {
            continue;
        }
        naula_repo_file file;
        memset(&file, 0, sizeof file);
        file.size = sizeof file;
        if (status != NAULA_OK || naula_repo_file_parse(bytes, size, &file, &read) != NAULA_OK) {
            admitted = -1;
        } else {
            admitted = names_home_number(context, run, &file);
        }
        naula_repo_file_release(&file);
        naula_memory_release(bytes);
    }
    naula_memory_release(commits);
    return admitted;
}

/**
 * Conditions 2 and 3 of spec 5.2 against the independent true tip: no admitted home other than `--home` holds the
 * stated commit there (`fork-id-in-original`), and `--home` was never an admitted home on that tip's line
 * (`id-changed`). An answer that cannot be read decides nothing and fails closed (`fork-unverifiable`).
 */
static void judge_against_witnesses(check_run *run, cli_context *context, const char *stated_commit) {
    const naula_history *reader = cli_history_reader(context->history);
    for (size_t index = 0; index < run->truth.home_count; index++) {
        if (check_is_home(run, &run->truth.homes[index]) || !cli_serves_true_tip(&run->truth, index)) {
            continue;
        }
        int contained = 0;
        naula_refusal asked = cli_fresh_refusal();
        naula_status status = reader->contains(reader->context, &run->truth.homes[index], run->truth.true_tip,
                                               stated_commit, &contained, &asked);
        if (status == NAULA_REFUSED && strcmp(asked.code, "missing_commit_or_ref") == 0) {
            contained = 0;
        } else if (status != NAULA_OK) {
            fork_unverifiable(run, asked.detail);
            return;
        }
        if (contained) {
            check_add(&run->findings, CHECK_ERROR, "fork-id-in-original",
                      "state the fork's own first commit on its first-parent line, one the original does not hold",
                      "the stated id %s is a commit the original holds at its true tip", run->file.id);
            return;
        }
    }
    int home_was_admitted = run->home_admitted;
    for (size_t index = 0; !home_was_admitted && index < run->truth.home_count; index++) {
        if (check_is_home(run, &run->truth.homes[index]) || !cli_serves_true_tip(&run->truth, index)) {
            continue;
        }
        int admitted = witness_admitted_home(context, run, &run->truth.homes[index], run->truth.true_tip);
        if (admitted < 0) {
            fork_unverifiable(run, "a version a witness of the original serves could not be read");
            return;
        }
        home_was_admitted = admitted;
    }
    if (home_was_admitted) {
        check_add(&run->findings, CHECK_ERROR, "id-changed", FORK_FIX,
                  "the place the change was pushed to was an admitted home of %s, so it may not state an id",
                  run->truth.file.id != NULL ? run->truth.file.id : run->root_id);
    }
}

/** A stated id the independent true tip does not state: conditions 1 to 3, judged on every run it is new. */
static void judge_new_stated_id(check_run *run, cli_context *context) {
    if (!stated_id_is_on_the_line(run) || context == NULL || !run->home_known) {
        return;
    }
    if (!run->witnessed) {
        check_unwitnessed(run, "states an id");
        return;
    }
    judge_against_witnesses(run, context, run->file.id + 4);
}

/**
 * A held `--previous` whose first-parent root is another than the change's makes the change another repository: a
 * root is no text the pusher wrote, and this comparison can only refuse, never pass, what the true tip would judge.
 */
static void keeps_the_previous_root(check_run *run) {
    const char *previous = run->arguments->previous;
    char previous_root[65];
    naula_refusal refusal = cli_fresh_refusal();
    if (previous == NULL || !check_git_has_commit(run->repository, previous) ||
        naula_git_first_parent_root(run->repository, previous, previous_root, &refusal) != NAULA_OK ||
        strcmp(previous_root, run->root) == 0) {
        return;
    }
    check_add(&run->findings, CHECK_ERROR, "id-changed", "keep the history the repo's id is the root of",
              "the change's first-parent root is %s and the previous tip's is %s, so it is another repository",
              run->root, previous_root);
}

/**
 * Spec 12.3 step 5 against the independent true tip: its root is the change's, an id it states is kept, and an id it
 * does not state is judged as new. A stated id the witnesses already carry was published from a home that was
 * admitted there, so only condition 1 is read again; nothing the pushed place served before counts.
 */
void check_identity(check_run *run, cli_context *context) {
    const char *stated = run->file.id;
    keeps_the_previous_root(run);
    if (!run->witnessed) {
        if (stated != NULL) {
            judge_new_stated_id(run, context);
        }
        return;
    }
    char tip_root[65];
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_git_first_parent_root(run->repository, run->truth.true_tip, tip_root, &refusal);
    const char *tip_stated = run->truth.file.id;
    if (status != NAULA_OK) {
        check_add_refusal(&run->findings, status, &refusal);
    } else if (strcmp(tip_root, run->root) != 0) {
        check_add(&run->findings, CHECK_ERROR, "id-changed", "keep the history the repo's id is the root of",
                  "the change's first-parent root is %s and the true tip's is %s, so it is another repository",
                  run->root, tip_root);
    } else if (tip_stated != NULL && (stated == NULL || strcmp(stated, tip_stated) != 0)) {
        check_add(&run->findings, CHECK_ERROR, "id-changed", "keep the id the repo states",
                  "the true tip states the id %s, and the change states %s", tip_stated,
                  stated == NULL ? "none" : stated);
    } else if (tip_stated != NULL) {
        stated_id_is_on_the_line(run);
    } else if (stated != NULL) {
        judge_new_stated_id(run, context);
    }
}
