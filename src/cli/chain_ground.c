#include "chain_ground.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chain_clone.h"
#include "naula/git.h"
#include "naula/memory.h"

#define ANSWER_LIMIT_MILLISECONDS (2u * 60u * 1000u)
#define DEVELOPMENT "development"
#define BELOW "refs/heads/"

#if defined(NAULA_TEST_HOOKS)
/** A script that ends with anything but 0 and 71 ends this process with the same, at once, as a kill would. */
naula_status chain_test_reach(const char *point, const char *name) {
    char *script = cli_environment("NAULA_TEST_CHAIN_SCRIPT");
    char *alias = script == NULL ? NULL : cli_format("alias.reach=!sh '%s'", script);
    const char *command[] = {"git", "-c", alias, "reach", point, name, NULL};
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    int is_without_memory = 0;
    if (alias != NULL && naula_run(command, NULL, NULL, &result, &refusal) == NAULA_OK) {
        is_without_memory = result.exit_code == 71;
        if (result.exit_code != 0 && !is_without_memory) {
            fprintf(stderr, "the script ended with %d at %s: %s\n", result.exit_code, point, result.error);
            fflush(NULL);
            _Exit(result.exit_code);
        }
        naula_run_result_release(&result);
    }
    naula_memory_release(alias);
    naula_memory_release(script);
    return is_without_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}
#endif

/** The tips of the branches a landing hangs on, each empty where the home has none of that name. */
typedef struct home_tips {
    char development[65];
    char working[65];
    char update[65];
} home_tips;

/** Reads the tip of exactly `branch` from what `git ls-remote` lists, which matches a name by its end. */
static void read_tip(const char *listed, const char *branch, char tip[65]) {
    size_t length = strlen(branch);
    tip[0] = '\0';
    for (const char *line = listed; *line != '\0'; line += strcspn(line, "\n"), line += *line == '\n') {
        size_t digits = strspn(line, "0123456789abcdef");
        int is_branch = strncmp(line + digits, "\t" BELOW, strlen("\t" BELOW)) == 0;
        const char *name = is_branch ? line + digits + strlen("\t" BELOW) : "";
        if (is_branch && (digits == 40 || digits == 64) && strcspn(name, "\r\n") == length &&
            strncmp(name, branch, length) == 0) {
            snprintf(tip, 65, "%.*s", (int)digits, line);
        }
    }
}

/** The branch the waiting commit is on: the update's, or the working one where nothing was left to move. */
static const char *branch_of(const chain_update *update) {
    return update->branch == NULL ? update->working_branch : update->branch;
}

static naula_status ask_for_tips(const chain_update *update, home_tips *tips, naula_refusal *refusal) {
    char *working = cli_format(BELOW "%s", update->working_branch);
    char *own = cli_format(BELOW "%s", branch_of(update));
    const char *arguments[] = {"ls-remote", "--end-of-options", update->url, BELOW DEVELOPMENT, working, own, NULL};
    naula_run_limits limits = {sizeof limits, ANSWER_LIMIT_MILLISECONDS, NULL, NULL};
    naula_run_result result;
    naula_status status = NAULA_OUT_OF_MEMORY;
    memset(&result, 0, sizeof result);
    if (working != NULL && own != NULL) {
        status = naula_git_run_limited(NULL, arguments, NULL, 0, &limits, &result, refusal);
    }
    if (status == NAULA_OK && result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK) {
        read_tip(result.output, DEVELOPMENT, tips->development);
        read_tip(result.output, update->working_branch, tips->working);
        read_tip(result.output, branch_of(update), tips->update);
    }
    naula_run_result_release(&result);
    naula_memory_release(working);
    naula_memory_release(own);
    return status;
}

/** Opens naula's clone and fetches into it; close it either way. */
static naula_status open_clone(const char *cache, const chain_update *update, chain_clone *clone, naula_refusal *refusal) {
    memset(clone, 0, sizeof *clone);
    naula_status status = chain_clone_open(cache, update->url, strlen(update->start) == 64, clone, refusal);
    return status == NAULA_OK ? chain_clone_fetch(clone, update->working_branch, refusal) : status;
}

/** Whether the working branch holds the commit; one the clone does not know after a fetch is held by nothing there. */
static naula_status is_on_working_branch(const char *cache, const chain_update *update, const char *commit, int *is_held,
                                         naula_refusal *refusal) {
    char *tip = cli_format(CHAIN_CLONE_BRANCHES "%s", update->working_branch);
    const char *arguments[] = {"merge-base", "--is-ancestor", commit, tip, NULL};
    chain_clone clone;
    naula_run_result result;
    memset(&result, 0, sizeof result);
    if (tip == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = open_clone(cache, update, &clone, refusal);
    if (status == NAULA_OK) {
        status = chain_clone_try(&clone, arguments, NULL, NULL, &result, refusal);
    }
    if (status == NAULA_OK) {
        *is_held = result.exit_code == 0;
    }
    naula_run_result_release(&result);
    chain_clone_close(&clone);
    naula_memory_release(tip);
    return status;
}

/** Why the branches do not stand as they have to for a landing, NULL where they do. */
static const char *find_change(const chain_update *update, const char *commit, const home_tips *tips) {
    if (strcmp(update->working_branch, DEVELOPMENT) != 0 && tips->development[0] != '\0') {
        return "its home has a " DEVELOPMENT " branch now";
    }
    if (tips->working[0] == '\0') {
        return "its working branch is gone";
    }
    if (strcmp(tips->working, update->start) != 0) {
        return "its working branch took another push";
    }
    return strcmp(tips->update, commit) != 0 ? "its update branch was moved" : NULL;
}

naula_status chain_ground_find(const char *cache, const chain_update *update, const char *commit, chain_ground *ground,
                               const char **moved, naula_refusal *refusal) {
    home_tips tips;
    int is_held = 0;
    *moved = NULL;
    naula_status status = ask_for_tips(update, &tips, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int is_custodys = strcmp(update->working_branch, DEVELOPMENT) == 0 || tips.development[0] == '\0';
    int is_at_start = strcmp(tips.working, update->start) == 0;
    if (is_custodys && tips.working[0] != '\0' && strcmp(tips.working, commit) == 0) {
        is_held = 1;
    } else if (is_custodys && tips.working[0] != '\0' && !is_at_start) {
        status = is_on_working_branch(cache, update, commit, &is_held, refusal);
    } else if (is_custodys && is_at_start && tips.update[0] == '\0') {
        *ground = CHAIN_GROUND_DROPPED;
        return NAULA_OK;
    }
    *moved = is_held ? NULL : find_change(update, commit, &tips);
    *ground = is_held ? CHAIN_GROUND_HELD : *moved != NULL ? CHAIN_GROUND_MOVED : CHAIN_GROUND_STANDS;
    return status;
}

static naula_status is_as_found(const chain_clone *clone, const chain_update *update, const char *commit, int *is_so,
                                naula_refusal *refusal) {
    char working[65];
    char own[65];
    naula_status status = chain_clone_tip(clone, update->working_branch, working, refusal);
    if (status == NAULA_OK) {
        status = chain_clone_tip(clone, branch_of(update), own, refusal);
    }
    *is_so = status == NAULA_OK && strcmp(working, update->start) == 0 && strcmp(own, commit) == 0;
    return status;
}

/** Without memory it answers so; any other way to fail is the host's refusal. */
static naula_status push(const chain_clone *clone, const chain_update *update, const char *commit, chain_push *pushed,
                         naula_refusal *refusal) {
    naula_run_result result;
    *pushed = CHAIN_PUSH_REFUSED;
    naula_status status = chain_clone_push(clone, commit, update->working_branch, &result, refusal);
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    if (result.exit_code == 0) {
        *pushed = CHAIN_PUSH_LANDED;
    } else {
        naula_refuse(refusal, "push-refused", "see that your credential may push there and no rule protects the branch",
                     "%s refused %s: %.700s", update->home, update->working_branch, result.error);
    }
    naula_run_result_release(&result);
    return NAULA_OK;
}

naula_status chain_ground_land(const char *cache, const chain_update *update, const char *commit, chain_push *pushed,
                               naula_refusal *refusal) {
    chain_clone clone;
    int is_so = 0;
    *pushed = CHAIN_PUSH_CHANGED;
    (void)CHAIN_REACH("passed", update->home);
    naula_status status = open_clone(cache, update, &clone, refusal);
    if (status == NAULA_OK) {
        status = is_as_found(&clone, update, commit, &is_so, refusal);
    }
    if (status == NAULA_OK && is_so) {
        status = CHAIN_REACH("landing", update->home);
    }
    if (status == NAULA_OK && is_so) {
        home_tips tips;
        status = ask_for_tips(update, &tips, refusal);
        is_so = status == NAULA_OK && find_change(update, commit, &tips) == NULL;
    }
    if (status == NAULA_OK && is_so) {
        (void)CHAIN_REACH("pushing", update->home);
        status = push(&clone, update, commit, pushed, refusal);
    }
    chain_clone_close(&clone);
    return status;
}
