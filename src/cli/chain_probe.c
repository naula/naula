#include "chain_probe.h"

#include <string.h>

#include "cli.h"
#include "naula/memory.h"
#include "parallel.h"
#include "status_git.h"
#include "status_internal.h"

#define WORKERS_AT_A_HOST 16

/** What git says of `arguments` in the checkout, NULL where it fails or says nothing. */
static naula_status ask(const char *path, const char *const *arguments, char **answer) {
    naula_run_result result;
    char *reason = NULL;
    *answer = NULL;
    naula_status status = status_git(path, arguments, &result, &reason);
    if (status != NAULA_OK || reason != NULL) {
        naula_memory_release(reason);
        return status;
    }
    if (result.output_length > 0) {
        *answer = result.output;
        result.output = NULL;
    }
    naula_run_result_release(&result);
    return NAULA_OK;
}

/**
 * Whether naula knows the host of the url and may ask it as it stands. One with a user is left to custody, as it may hold a
 * password too, which the arguments of the git that asks would show to every program here.
 */
static int is_askable(const char *url) {
    naula_home home;
    char *name = NULL;
    if (!cli_clone_url_is_allowed(url)) {
        return 0;
    }
    int is_known = cli_home_for_url(url, &home, &name);
    naula_home_release(&home);
    naula_memory_release(name);
    return is_known && !cli_read_url(url).has_user;
}

/** Lists the two branches custody may read, outside any checkout, so that none's configuration has a say in it. */
static naula_status ask_host(const char *url, char **listed) {
    const char *arguments[] = {"-c", "http.lowSpeedLimit=1", "-c", "http.lowSpeedTime=30", "ls-remote",
                               "--end-of-options", url, "HEAD", "refs/heads/development", NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = cli_git(NULL, arguments, &result, &ignored);
    *listed = NULL;
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    *listed = result.output;
    result.output = NULL;
    naula_run_result_release(&result);
    return NAULA_OK;
}

/** The newest commit of `development`, else of the default branch, as `git ls-remote` lists them; 0 for neither. */
static int read_tip(const char *listed, char tip[65]) {
    const char *development = strstr(listed, "\trefs/heads/development");
    const char *line = development == NULL ? strstr(listed, "\tHEAD") : development;
    const char *start = line;
    while (start != NULL && start > listed && start[-1] != '\n') {
        start--;
    }
    size_t length = line == NULL ? 0 : (size_t)(line - start);
    if (length != 40 && length != 64) {
        return 0;
    }
    memcpy(tip, start, length);
    tip[length] = '\0';
    return 1;
}

static naula_status lacks_file(const char *path, const char *tip, int *lacks) {
    const char *holds[] = {"rev-parse", "--verify", "--quiet", "--end-of-options", NULL, NULL};
    const char *lists[] = {"ls-tree", "--name-only", "--full-tree", tip, NULL};
    char *tree = cli_format("%s^{tree}", tip);
    char *found = NULL;
    char *names = NULL;
    holds[4] = tree;
    naula_status status = tree == NULL ? NAULA_OUT_OF_MEMORY : ask(path, holds, &found);
    if (status == NAULA_OK && found != NULL) {
        status = ask(path, lists, &names);
    }
    int has_file = names != NULL && (strncmp(names, "repo.json\n", 10) == 0 || strstr(names, "\nrepo.json\n") != NULL);
    *lacks = names != NULL && !has_file;
    naula_memory_release(names);
    naula_memory_release(found);
    naula_memory_release(tree);
    return status;
}

/** Whether the remote leads to a home that holds no repo.json for certain, or only to another folder of this disk. */
static naula_status leads_to_none(const char *path, const char *remote, int *is_none) {
    const char *arguments[] = {"remote", "get-url", remote, NULL};
    char *url = NULL;
    char *listed = NULL;
    char tip[65];
    *is_none = 0;
    naula_status status = ask(path, arguments, &url);
    if (status == NAULA_OK && url != NULL) {
        url[strcspn(url, "\r\n")] = '\0';
        if (is_askable(url)) {
            status = ask_host(url, &listed);
        } else {
            *is_none = status_url_is_local(url);
        }
    }
    if (status == NAULA_OK && listed != NULL && read_tip(listed, tip)) {
        status = lacks_file(path, tip, is_none);
    }
    naula_memory_release(listed);
    naula_memory_release(url);
    return status;
}

/** A remote that keeps `naula-at` may name other homes than its url, so such a checkout is never told by its urls. */
static naula_status keeps_places(const char *path, int *keeps) {
    const char *arguments[] = {"config", "--get-regexp", "^remote\\..*\\.naula-at$", NULL};
    char *kept = NULL;
    naula_status status = ask(path, arguments, &kept);
    *keeps = kept != NULL;
    naula_memory_release(kept);
    return status;
}

static void probe(void *context, size_t index) {
    const char *arguments[] = {"remote", NULL};
    chain_probe *each = &((chain_probe *)context)[index];
    char *remotes = NULL;
    int keeps = 0;
    each->status = keeps_places(each->path, &keeps);
    if (each->status == NAULA_OK && !keeps) {
        each->status = ask(each->path, arguments, &remotes);
    }
    int is_none = each->status == NAULA_OK && remotes != NULL;
    for (char *line = remotes; is_none && each->status == NAULA_OK && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        char *next = line + length + strspn(line + length, "\r\n");
        line[length] = '\0';
        each->status = leads_to_none(each->path, line, &is_none);
        line = next;
    }
    each->is_without_file = is_none && each->status == NAULA_OK;
    naula_memory_release(remotes);
}

naula_status chain_probe_all(chain_probe *probes, size_t count) {
    size_t workers = cli_worker_count();
    cli_for_each(count, workers < WORKERS_AT_A_HOST ? workers : WORKERS_AT_A_HOST, probe, probes);
    for (size_t index = 0; index < count; index++) {
        if (probes[index].status != NAULA_OK) {
            return probes[index].status;
        }
    }
    return NAULA_OK;
}
