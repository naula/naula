#include "chain_clone.h"

#include <stdio.h>
#include <string.h>

#include "download/sha256.h"
#include "naula/git.h"
#include "naula/memory.h"

#define WAIT_MILLISECONDS (10u * 60u * 1000u)
#define POLL_MILLISECONDS 100u
#define ARGUMENT_LIMIT 70

/** The attributes no file of the repo can override, so a file is in the work tree as it is in the commit. */
static const char ATTRIBUTES[] = "* -text !eol -filter -ident !working-tree-encoding\n";

/**
 * What the clone's own configuration sets against the user's. `naula.clone` is written with it in one go, so a clone that
 * has it was made whole; raise it when this changes.
 *
 * @implNote A repo cannot track a file below `.git`, so no hook is ever found at `core.hooksPath`.
 */
static const char SETTINGS[] = "[core]\n"
                               "\thooksPath = .git/no-hooks\n"
                               "\tautocrlf = false\n"
                               "\tfsmonitor = false\n"
                               "\tlongpaths = true\n"
                               "[submodule]\n"
                               "\trecurse = false\n"
                               "[fetch]\n"
                               "\trecurseSubmodules = false\n"
                               "[gc]\n"
                               "\tauto = 0\n"
                               "[maintenance]\n"
                               "\tauto = false\n"
                               "[naula]\n"
                               "\tclone = 1\n";

void chain_clone_hash(const char *text, size_t digits, char *hex) {
    download_sha256 hash;
    char whole[DOWNLOAD_SHA256_HEX_SIZE];
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)text, strlen(text));
    download_sha256_hex(&hash, whole);
    memcpy(hex, whole, digits);
    hex[digits] = '\0';
}

/**
 * @implNote Named outright, the repository is never looked for: a broken clone fails and no repo around it answers. More
 * arguments than git is ever given are refused where git is run, so none is left out here unsaid.
 */
naula_status chain_clone_try(const chain_clone *clone, const char *const *arguments, const char *const *variables,
                             const naula_run_limits *limits, naula_run_result *result, naula_refusal *refusal) {
    static const char *const none[] = {NULL};
    const char *command[ARGUMENT_LIMIT + 1] = {"--git-dir=.git", "--work-tree=."};
    size_t count = 2;
    for (size_t index = 0; arguments[index] != NULL && count < ARGUMENT_LIMIT; index++) {
        command[count++] = arguments[index];
    }
    command[count] = NULL;
    return naula_git_run_with_variables(clone->path, command, variables == NULL ? none : variables, NULL, 0, limits, result,
                                        refusal);
}

naula_status chain_clone_git(const chain_clone *clone, const char *const *arguments, naula_run_result *result,
                             naula_refusal *refusal) {
    naula_status status = chain_clone_try(clone, arguments, NULL, NULL, result, refusal);
    if (status == NAULA_OK && result->exit_code != 0) {
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status chain_clone_ask(const chain_clone *clone, const char *const *arguments, char **line, naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = chain_clone_git(clone, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (line != NULL) {
        *line = cli_format("%.*s", (int)strcspn(result.output, "\r\n"), result.output);
        status = *line == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status refuse_unwritable(const char *path, unsigned long error, naula_refusal *refusal) {
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse(refusal, "clone-unwritable", "check the cache folder can be written, and close what holds a file there",
                 "naula's own clone at %s cannot be changed: %s", path, why);
    return NAULA_REFUSED;
}

/** Waits for another run's clone, whose check alone may take minutes. */
static naula_status lock(chain_clone *clone, naula_refusal *refusal) {
    char *name = cli_format("%s.lock", clone->name);
    naula_status status = name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_REFUSED;
    int is_busy = 1;
    unsigned long error = 0;
    for (unsigned waited = 0; status == NAULA_REFUSED && is_busy; waited += POLL_MILLISECONDS) {
        status = disk_lock_try(clone->folder, name, &is_busy, &clone->lock, &error);
        if (status != NAULA_REFUSED) {
            break;
        }
        if (!is_busy) {
            status = refuse_unwritable(clone->path, error, refusal);
        } else if (waited >= WAIT_MILLISECONDS) {
            naula_refuse(refusal, "update-busy", "run again once the other naula has finished",
                         "another naula has held the clone of %s for over ten minutes", clone->url);
            break;
        } else {
            cli_pause_milliseconds(POLL_MILLISECONDS);
        }
    }
    naula_memory_release(name);
    return status;
}

/**
 * Makes the empty repository with none of the user's configuration, whose hooks and templates would else act in it.
 *
 * @implNote A git before 2.32 does not know GIT_CONFIG_GLOBAL, and knows no hook by configuration either.
 */
static naula_status initialise(const chain_clone *clone, naula_refusal *refusal) {
    static const char *const without_configuration[] = {"GIT_CONFIG_GLOBAL=/dev/null", "GIT_CONFIG_NOSYSTEM=1", NULL};
    const char *sha1[] = {"init", "--quiet", "--template=", clone->path, NULL};
    const char *sha256[] = {"init", "--quiet", "--template=", "--object-format=sha256", clone->path, NULL};
    const char *const *arguments = clone->is_sha256 ? sha256 : sha1;
    naula_run_result result;
    naula_status status = naula_git_run_with_variables(clone->folder, arguments, without_configuration, NULL, 0, NULL,
                                                       &result, refusal);
    if (status == NAULA_OK) {
        if (result.exit_code != 0) {
            cli_git_refusal(arguments, &result, refusal);
            status = NAULA_REFUSED;
        }
        naula_run_result_release(&result);
    }
    return status;
}

static naula_status write_settings(const chain_clone *clone, naula_refusal *refusal) {
    char *git = cli_join(clone->path, ".git");
    char *information = git == NULL ? NULL : cli_join(git, "info");
    char *config = git == NULL ? NULL : cli_join(git, "config");
    char *whole = NULL;
    uint8_t *made = NULL;
    size_t length = 0;
    unsigned long error = 0;
    naula_status status = information == NULL || config == NULL ? NAULA_OUT_OF_MEMORY
                                                                : cli_make_folders(information, refusal);
    if (status == NAULA_OK) {
        status = cli_read_file(config, &made, &length, refusal);
    }
    if (status == NAULA_OK) {
        whole = cli_format("%s%s", (const char *)made, SETTINGS);
        status = whole == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = disk_file_replace(information, "attributes", (const uint8_t *)ATTRIBUTES, strlen(ATTRIBUTES),
                                   DISK_FOR_NAULA_FILE, &error);
        if (status == NAULA_OK) {
            status = disk_file_replace(git, "config", (const uint8_t *)whole, strlen(whole), DISK_FOR_NAULA_FILE, &error);
        }
        status = status == NAULA_OK || status == NAULA_OUT_OF_MEMORY ? status
                                                                     : refuse_unwritable(clone->path, error, refusal);
    }
    naula_memory_release(made);
    naula_memory_release(whole);
    naula_memory_release(config);
    naula_memory_release(information);
    naula_memory_release(git);
    return status;
}

naula_status chain_clone_renew(chain_clone *clone, naula_refusal *refusal) {
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    naula_status status =
        cli_exists(clone->path) ? disk_tree_remove(clone->folder, clone->name, &reason, &error) : NAULA_OK;
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        return refuse_unwritable(clone->path, error, refusal);
    }
    if (status == NAULA_OK) {
        status = initialise(clone, refusal);
    }
    if (status == NAULA_OK) {
        status = write_settings(clone, refusal);
    }
    clone->is_new = status == NAULA_OK;
    return status;
}

static naula_status is_whole(const chain_clone *clone, int *whole, naula_refusal *refusal) {
    const char *arguments[] = {"config", "--local", "--get", "naula.clone", NULL};
    naula_run_result result;
    *whole = 0;
    if (!cli_is_folder(clone->path)) {
        return NAULA_OK;
    }
    naula_status status = chain_clone_try(clone, arguments, NULL, NULL, &result, refusal);
    if (status == NAULA_OK) {
        *whole = result.exit_code == 0 && strcspn(result.output, "\r\n") == 1 && result.output[0] == '1';
        naula_run_result_release(&result);
    }
    return status;
}

/** Turns off the hook the `key` `hook.<name>.command` of the user's configuration sets up. */
static naula_status silence_hook(const chain_clone *clone, const char *key, naula_refusal *refusal) {
    static const char ending[] = ".command";
    size_t length = strlen(key);
    if (length <= sizeof ending - 1 || strcmp(key + length - (sizeof ending - 1), ending) != 0) {
        return NAULA_OK;
    }
    char *enabled = cli_format("%.*s.enabled", (int)(length - (sizeof ending - 1)), key);
    const char *arguments[] = {"config", "--local", enabled, "false", NULL};
    naula_status status = enabled == NULL ? NAULA_OUT_OF_MEMORY : chain_clone_ask(clone, arguments, NULL, refusal);
    naula_memory_release(enabled);
    return status;
}

/** Hooks git 2.54 runs by configuration are found at no `core.hooksPath`, and each is turned off by its own name. */
static naula_status silence_hooks(const chain_clone *clone, naula_refusal *refusal) {
    const char *arguments[] = {"config", "--null", "--name-only", "--get-regexp", "^hook\\.", NULL};
    naula_run_result result;
    naula_status status = chain_clone_try(clone, arguments, NULL, NULL, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t at = 0; status == NAULA_OK && at < result.output_length; at += strlen(result.output + at) + 1) {
        status = silence_hook(clone, result.output + at, refusal);
    }
    naula_run_result_release(&result);
    return status;
}

naula_status chain_clone_open(const char *cache_directory, const char *url, int is_sha256, chain_clone *clone,
                              naula_refusal *refusal) {
    char hex[17];
    int whole = 0;
    chain_clone_hash(url, sizeof hex - 1, hex);
    clone->is_sha256 = is_sha256;
    clone->url = naula_memory_duplicate_text(url);
    clone->name = naula_memory_duplicate_text(hex);
    clone->folder = cli_join(cache_directory, "chain");
    clone->path = clone->folder == NULL ? NULL : cli_join(clone->folder, hex);
    if (clone->url == NULL || clone->name == NULL || clone->path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = cli_make_folders(clone->folder, refusal);
    if (status == NAULA_OK) {
        status = lock(clone, refusal);
    }
    if (status == NAULA_OK) {
        status = is_whole(clone, &whole, refusal);
    }
    return status == NAULA_OK && !whole ? chain_clone_renew(clone, refusal) : status;
}

void chain_clone_close(chain_clone *clone) {
    disk_lock_release(clone->lock);
    naula_memory_release(clone->folder);
    naula_memory_release(clone->name);
    naula_memory_release(clone->path);
    naula_memory_release(clone->url);
    memset(clone, 0, sizeof *clone);
}

static naula_status fetch(const chain_clone *clone, const char *refspec, naula_refusal *refusal) {
    const char *arguments[] = {"-c", "http.lowSpeedLimit=1", "-c", "http.lowSpeedTime=60", "fetch", "--quiet", "--no-tags",
                               "--prune", "--no-recurse-submodules", "--end-of-options", clone->url, refspec,
                               "+refs/heads/naula-update/*:" CHAIN_CLONE_BRANCHES "naula-update/*", NULL};
    naula_run_limits limits = {sizeof limits, CHAIN_CLONE_TIME_LIMIT_MILLISECONDS, NULL, NULL};
    naula_run_result result;
    naula_status status = silence_hooks(clone, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = chain_clone_try(clone, arguments, NULL, &limits, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

naula_status chain_clone_fetch(const chain_clone *clone, const char *branch, naula_refusal *refusal) {
    char *refspec = cli_format("+refs/heads/%s:" CHAIN_CLONE_BRANCHES "%s", branch, branch);
    naula_status status = refspec == NULL ? NAULA_OUT_OF_MEMORY : fetch(clone, refspec, refusal);
    naula_memory_release(refspec);
    return status;
}

naula_status chain_clone_push(const chain_clone *clone, const char *commit, const char *branch, naula_run_result *result,
                              naula_refusal *refusal) {
    char *refspec = cli_format("%s:refs/heads/%s", commit, branch);
    const char *arguments[] = {"--git-dir=.git", "--work-tree=.", "-c", "push.pushOption=", "push", "--porcelain",
                               "--no-verify", "--no-signed", "--no-follow-tags", "--no-recurse-submodules",
                               "--end-of-options", clone->url, refspec, NULL};
    naula_run_limits limits = {sizeof limits, CHAIN_CLONE_TIME_LIMIT_MILLISECONDS, NULL, NULL};
    if (refspec == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = naula_git_push(clone->path, clone->url, arguments, &limits, result, refusal);
    naula_memory_release(refspec);
    return status;
}

naula_status chain_clone_tip(const chain_clone *clone, const char *branch, char tip[65], naula_refusal *refusal) {
    char *name = cli_format(CHAIN_CLONE_BRANCHES "%s^{commit}", branch);
    const char *arguments[] = {"rev-parse", "--verify", "--quiet", name, NULL};
    naula_run_result result;
    tip[0] = '\0';
    if (name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = chain_clone_try(clone, arguments, NULL, NULL, &result, refusal);
    naula_memory_release(name);
    if (status == NAULA_OK) {
        if (result.exit_code == 0) {
            snprintf(tip, 65, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
        }
        naula_run_result_release(&result);
    }
    return status;
}

naula_status chain_clone_file(const chain_clone *clone, const char *commit, char mode[8], naula_run_result *result,
                              naula_refusal *refusal) {
    const char *list[] = {"ls-tree", commit, "--", "repo.json", NULL};
    char *object = cli_format("%s:repo.json", commit);
    const char *read[] = {"cat-file", "blob", object, NULL};
    char *entry = NULL;
    naula_status status = object == NULL ? NAULA_OUT_OF_MEMORY : chain_clone_ask(clone, list, &entry, refusal);
    if (status == NAULA_OK) {
        snprintf(mode, 8, "%.*s", (int)strcspn(entry, " "), entry);
        if (strcmp(mode, "100644") != 0 && strcmp(mode, "100755") != 0) {
            naula_refuse(refusal, "repo-file-missing", "commit repo.json there as a plain file",
                         "%.12s holds no repo.json that is a plain file", commit);
            status = NAULA_REFUSED;
        }
    }
    if (status == NAULA_OK) {
        status = chain_clone_git(clone, read, result, refusal);
    }
    naula_memory_release(entry);
    naula_memory_release(object);
    return status;
}

naula_status chain_clone_check_out(const chain_clone *clone, const char *commit, naula_refusal *refusal) {
    const char *arguments[] = {"checkout", "--quiet", "--force", "--detach", commit, NULL};
    const char *clean[] = {"clean", "--quiet", "-ffdx", NULL};
    naula_status status = chain_clone_ask(clone, arguments, NULL, refusal);
    return status == NAULA_OK ? chain_clone_ask(clone, clean, NULL, refusal) : status;
}
