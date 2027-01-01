#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#endif

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "helper.h"
#include "forge_common.h"
#include "host_patience.h"
#include "naula/git.h"
#include "naula/json.h"
#include "naula/memory.h"

#define REMOTE_PREFIX "naula::"

/**
 * git reads the helper's answers from its standard output, so that stream is kept for them alone and standard output
 * becomes standard error: everything the commands print reaches the person, never git's parser.
 */
static FILE *take_protocol_stream(void) {
    fflush(stdout);
#if defined(_WIN32)
    int kept = _dup(_fileno(stdout));
    if (kept < 0 || _dup2(_fileno(stderr), _fileno(stdout)) != 0) {
        return NULL;
    }
    _setmode(kept, _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
    return _fdopen(kept, "wb");
#else
    int kept = dup(STDOUT_FILENO);
    if (kept < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        return NULL;
    }
    fcntl(kept, F_SETFD, FD_CLOEXEC);
    return fdopen(kept, "wb");
#endif
}

/** The id the remote names: git hands the address after `naula::`, and the whole url when it was given alone. */
static naula_status read_remote(const char *address, char hex[65], naula_refusal *refusal) {
    if (strncmp(address, REMOTE_PREFIX, strlen(REMOTE_PREFIX)) == 0) {
        address += strlen(REMOTE_PREFIX);
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_status status = naula_id_parse(address, strlen(address), &id, refusal);
    if (status == NAULA_OK && (id.kind != NAULA_ID_GIT || id.segment_count > 0)) {
        naula_refuse(refusal, "remote-not-a-repo", "write the remote as naula::git:<hex>",
                     "%s names no whole repo by its git id", address);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        snprintf(hex, 65, "%s", id.commit);
    }
    naula_id_release(&id);
    return status;
}

/** The repository git runs the helper for, and the checkout around it when its folder is a `.git`. */
static naula_status find_repository(helper *session) {
    char *named = cli_environment("GIT_DIR");
    if (named == NULL) {
        return NAULA_OK;
    }
    session->git_dir = cli_absolute_path(named);
    naula_memory_release(named);
    if (session->git_dir == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t length = strlen(session->git_dir);
    if (length > 5 && strcmp(session->git_dir + length - 5, "/.git") == 0) {
        session->work_tree = cli_format("%.*s", (int)(length - 5), session->git_dir);
        return session->work_tree == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return NAULA_OK;
}

/** A configured remote's name, kept only when it can stand in a config key; git passes the url there otherwise. */
static void keep_remote_name(helper *session, int count, char **values) {
    const char *name = count == 3 ? values[1] : "";
    size_t length = strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_");
    if (length > 0 && name[length] == '\0' && length < sizeof session->remote) {
        snprintf(session->remote, sizeof session->remote, "%s", name);
    }
}

static int start(helper *session, int count, char **values) {
    naula_refusal refusal = cli_fresh_refusal();
    if (count < 2 || count > 3) {
        fputs("usage: git-remote-naula <remote> [naula::git:<hex>], as git runs it\n", stderr);
        return CLI_USAGE;
    }
    keep_remote_name(session, count, values);
    naula_status status = read_remote(values[count - 1], session->id_hex, &refusal);
    if (status == NAULA_OK) {
        status = find_repository(session);
    }
    if (status == NAULA_OK) {
        status = naula_git_check_version(&refusal);
    }
    if (status != NAULA_OK) {
        helper_print_refusal("naula", &refusal);
        return CLI_REFUSED;
    }
    session->protocol = take_protocol_stream();
    if (session->protocol == NULL) {
        fputs("naula: protocol-unwritable: the answers to git could not be kept apart from what naula prints\n", stderr);
        return CLI_REFUSED;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    return helper_serve(session, stdin) == 0 ? CLI_DONE : CLI_REFUSED;
}

int main(int count, char **values) {
    cli_forbid_dialogs();
    naula_json_use_allocator();
    naula_forge_use_patience(host_patience_ask);
    helper session;
    memset(&session, 0, sizeof session);
    int code = start(&session, count, values);
    helper_release(&session);
    return code;
}
