#include "ci_hosts.h"

#include <string.h>

#include "cli.h"
#include "naula/memory.h"

static naula_status add_provider(ci_hosts *hosts, const char *provider, naula_refusal *refusal) {
    for (size_t index = 0; index < hosts->count; index++) {
        if (strcmp(hosts->providers[index], provider) == 0) {
            return NAULA_OK;
        }
    }
    if (hosts->count == CI_HOST_LIMIT) {
        naula_refuse_on_one_line(refusal, "ci-hosts-too-many", "state fewer kinds of host in repo.json",
                                 "the homes are on more than %d kinds of git host", CI_HOST_LIMIT);
        return NAULA_REFUSED;
    }
    hosts->providers[hosts->count] = naula_memory_duplicate_text(provider);
    return hosts->providers[hosts->count++] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status add_url(ci_hosts *hosts, const char *url, naula_refusal *refusal) {
    naula_home home;
    char *name = NULL;
    memset(&home, 0, sizeof home);
    home.size = sizeof home;
    naula_status status = NAULA_OK;
    if (cli_home_for_url(url, &home, &name)) {
        status = add_provider(hosts, home.provider, refusal);
        naula_memory_release(name);
        naula_home_release(&home);
    }
    return status;
}

static naula_status add_stated(const char *repository, ci_hosts *hosts, size_t *stated, naula_refusal *refusal) {
    naula_repo_file file;
    naula_status status = cli_read_repo_file(repository, &file, refusal);
    *stated = 0;
    if (status != NAULA_OK) {
        return status == NAULA_NOT_FOUND ? NAULA_OK : status;
    }
    *stated = file.home_count;
    for (size_t index = 0; status == NAULA_OK && index < file.home_count; index++) {
        const naula_home *home = &file.homes[index];
        if (home->kind == NAULA_HOME_PROVIDER) {
            status = add_provider(hosts, home->provider, refusal);
        } else if (home->kind == NAULA_HOME_URL) {
            status = add_url(hosts, home->url, refusal);
        }
    }
    naula_repo_file_release(&file);
    return status;
}

static naula_status add_remotes(const char *repository, ci_hosts *hosts, naula_refusal *refusal) {
    char *urls[CLI_REMOTE_LIMIT];
    size_t count = 0;
    naula_status status = cli_remote_urls(repository, urls, &count, refusal);
    for (size_t index = 0; index < count; index++) {
        if (status == NAULA_OK) {
            status = add_url(hosts, urls[index], refusal);
        }
        naula_memory_release(urls[index]);
    }
    return status;
}

naula_status ci_hosts_find(const char *repository, ci_hosts *hosts, naula_refusal *refusal) {
    size_t stated = 0;
    memset(hosts, 0, sizeof *hosts);
    naula_status status = add_stated(repository, hosts, &stated, refusal);
    if (status == NAULA_OK && stated == 0) {
        status = add_remotes(repository, hosts, refusal);
    }
    if (status == NAULA_OK && hosts->count == 0) {
        naula_refuse_on_one_line(refusal, "ci-no-host", "state a home in repo.json, or add the repo's address as a remote",
                                 "%s has no home on a git host naula knows", repository);
        status = NAULA_REFUSED;
    }
    return status;
}

void ci_hosts_release(ci_hosts *hosts) {
    for (size_t index = 0; index < hosts->count; index++) {
        naula_memory_release(hosts->providers[index]);
    }
    memset(hosts, 0, sizeof *hosts);
}
