#include <string.h>

#include "cli.h"
#include "naula/git.h"
#include "naula/memory.h"

#define PORT_DIGITS_LIMIT 5
#define NO_PORT (-1L)

/** What a host serves git over. */
#define SERVES_WEB 1
#define SERVES_SSH 2
#define SERVES_SSH_AT_443 4

/** A name of a host whose account and name a url states; `host` is what a home there states as its host, NULL for none. */
typedef struct known_host {
    const char *named;
    const char *provider;
    const char *host;
    int serves;
} known_host;

static const known_host known_hosts[] = {
    {"github.com", "github", NULL, SERVES_WEB | SERVES_SSH},
    {"www.github.com", "github", NULL, SERVES_WEB | SERVES_SSH},
    {"ssh.github.com", "github", NULL, SERVES_SSH | SERVES_SSH_AT_443},
    {"codeberg.org", "forgejo", "codeberg.org", SERVES_WEB | SERVES_SSH},
    {"www.codeberg.org", "forgejo", "codeberg.org", SERVES_WEB},
#if defined(NAULA_TEST_HOOKS)
    {"forge.invalid", "forge", NULL, SERVES_WEB | SERVES_SSH},
    {"www.forge.invalid", "forge", NULL, SERVES_WEB | SERVES_SSH},
    {"ssh.forge.invalid", "forge", NULL, SERVES_SSH | SERVES_SSH_AT_443},
#endif
};

/** `decodes_host`: git undoes percent signs in the whole of such a url before it looks for the host in it. */
typedef struct url_scheme {
    const char *name;
    long port;
    int needs;
    int decodes_host;
} url_scheme;

static const url_scheme schemes[] = {
    {"https", 443, SERVES_WEB, 0}, {"http", 80, SERVES_WEB, 0},   {"git", 9418, SERVES_WEB, 1},
    {"ssh", 22, SERVES_SSH, 1},    {"git+ssh", 22, SERVES_SSH, 1}, {"ssh+git", 22, SERVES_SSH, 1},
};

static const url_scheme ssh_without_scheme = {"", 22, SERVES_SSH, 0};

static int starts_with(const char *text, const char *start) {
    return strncmp(text, start, strlen(start)) == 0;
}

static int is_text(const char *text, size_t length, const char *wanted) {
    return strlen(wanted) == length && strncmp(text, wanted, length) == 0;
}

static char lowered(char character) {
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

static const known_host *find_host(const char *host, size_t length) {
    length -= length > 1 && host[length - 1] == '.';
    for (size_t index = 0; index < sizeof known_hosts / sizeof known_hosts[0]; index++) {
        const char *named = known_hosts[index].named;
        size_t same = 0;
        while (same < length && named[same] != '\0' && lowered(host[same]) == named[same]) {
            same++;
        }
        if (same == length && named[same] == '\0') {
            return &known_hosts[index];
        }
    }
    return NULL;
}

static const url_scheme *find_scheme(const char *url, size_t length) {
    for (size_t index = 0; index < sizeof schemes / sizeof schemes[0]; index++) {
        if (is_text(url, length, schemes[index].name)) {
            return &schemes[index];
        }
    }
    return NULL;
}

/** The length of what stands before `://` where that is a scheme, 0 for a url without one. */
static size_t scheme_length(const char *url) {
    size_t length = strspn(url, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+-.");
    return starts_with(url + length, "://") ? length : 0;
}

/** Whether the host serves what the scheme asks for at the port, which a url may leave to git or to ssh. */
static int is_served(const known_host *known, const url_scheme *scheme, long port) {
    if (scheme == NULL || (known->serves & scheme->needs) == 0) {
        return 0;
    }
    return port == NO_PORT || port == scheme->port ||
           (port == 443 && scheme->needs == SERVES_SSH && (known->serves & SERVES_SSH_AT_443) != 0);
}

static int is_segment(const char *text, size_t length) {
    static const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.";
    return strspn(text, allowed) >= length && length > 0 && !is_text(text, length, ".") && !is_text(text, length, "..");
}

/** Fills the account and the name from `<account>/<name>[.git][/]`, and 0 for a path of another form. */
static int take_path(const char *path, const known_host *known, cli_url *read) {
    size_t length = strlen(path);
    size_t account = strcspn(path, "/");
    length -= length > 0 && path[length - 1] == '/';
    if (account >= length) {
        return 0;
    }
    size_t name = length - account - 1;
    if (name > 4 && strncmp(path + length - 4, ".git", 4) == 0) {
        name -= 4;
    }
    if (!is_segment(path, account) || !is_segment(path + account + 1, name)) {
        return 0;
    }
    read->provider = known->provider;
    read->home_host = known->host;
    read->account = path;
    read->account_length = account;
    read->name = path + account + 1;
    read->name_length = name;
    return 1;
}

/** Reads `[:port]` at the end of what names the host, 0 where something else stands there. */
static int take_port(const char *text, size_t length, long *port) {
    *port = NO_PORT;
    if (length == 0) {
        return 1;
    }
    if (length < 2 || length > PORT_DIGITS_LIMIT + 1) {
        return 0;
    }
    *port = 0;
    for (size_t index = 1; index < length; index++) {
        if (text[index] < '0' || text[index] > '9') {
            return 0;
        }
        *port = *port * 10 + (text[index] - '0');
    }
    return 1;
}

static int holds_any(const char *text, size_t length, const char *characters) {
    return strcspn(text, characters) < length;
}

/**
 * Reads `[user@]<host>[:port]`, the `length` bytes at `text`, and the `path` behind it. What git, curl and ssh could take
 * for different hosts is read as none: a wrong host would give a clone to another repo.
 */
static void read_host(const char *text, size_t length, const url_scheme *scheme, const char *path, cli_url *read) {
    size_t user = strcspn(text, "@");
    read->has_user = user < length;
    const char *host = read->has_user ? text + user + 1 : text;
    size_t rest = length - (size_t)(host - text);
    size_t named = strcspn(host, ":");
    long port = NO_PORT;
    named = named < rest ? named : rest;
    read->names = CLI_URL_UNREAD;
    if (named == 0 || holds_any(text, length, "?#\\[] \t") || holds_any(host, rest, "@%") ||
        (scheme != NULL && scheme->decodes_host && holds_any(text, length, "%")) ||
        !take_port(host + named, rest - named, &port)) {
        return;
    }
    const known_host *known = find_host(host, named);
    read->host = host;
    read->host_length = named;
    if (known == NULL) {
        read->names = scheme != NULL && scheme->needs == SERVES_SSH ? CLI_URL_AN_SSH_HOST : CLI_URL_A_HOST;
        return;
    }
    int is_repo = is_served(known, scheme, port) && take_path(path, known, read);
    read->names = is_repo ? CLI_URL_A_REPO : CLI_URL_A_KNOWN_HOST;
}

cli_url cli_read_url(const char *url) {
    cli_url read;
    size_t scheme = scheme_length(url);
    size_t colon = strcspn(url, ":");
    size_t slash = strcspn(url, "/\\");
    memset(&read, 0, sizeof read);
    if (starts_with(url, "naula::") || (url[colon] == '\0' && url[slash] == '\0')) {
        read.names = CLI_URL_NO_PLACE;
    } else if (scheme > 0 && !starts_with(url, "file://")) {
        const char *text = url + scheme + strlen("://");
        size_t length = strcspn(text, "/");
        read_host(text, length, find_scheme(url, scheme), text + length + (text[length] == '/'), &read);
    } else if (scheme > 0 || colon > slash || colon <= 1) {
        read.names = CLI_URL_A_DISK;
    } else if (url[colon + 1] == ':') {
        read.names = CLI_URL_UNREAD;
    } else {
        const char *path = url + colon + 1;
        read_host(url, colon, &ssh_without_scheme, path + (path[0] == '/'), &read);
    }
    return read;
}

char *cli_url_fault(const cli_url *read) {
    switch (read->names) {
    case CLI_URL_NO_PLACE:
        return naula_memory_duplicate_text("it names no place");
    case CLI_URL_A_DISK:
        return naula_memory_duplicate_text("it is a place on a disk, which does not say whose repo it is");
    case CLI_URL_A_HOST:
    case CLI_URL_AN_SSH_HOST:
        return cli_format("naula knows no host %.*s", (int)read->host_length, read->host);
    case CLI_URL_A_KNOWN_HOST:
        return cli_format("naula knows the host %.*s, but reads a repo there only from <account>/<name>, at a port where "
                          "that host serves git",
                          (int)read->host_length, read->host);
    default:
        return naula_memory_duplicate_text("naula reads no host from a url of this form");
    }
}

char *cli_url_shown(const char *url) {
    const char *scheme = strstr(url, "://");
    if (scheme == NULL) {
        return naula_memory_duplicate_text(url);
    }
    const char *host = scheme + strlen("://");
    const char *end = host + strcspn(host, "/");
    for (const char *each = host; each < end; each++) {
        host = *each == '@' ? each + 1 : host;
    }
    char *shown = cli_format("%.*s%s", (int)(scheme + strlen("://") - url), url, host);
    if (shown != NULL) {
        naula_git_hide_credentials(shown);
    }
    return shown;
}

int cli_home_for_url(const char *url, naula_home *home, char **name) {
    memset(home, 0, sizeof *home);
    home->size = sizeof *home;
    home->kind = NAULA_HOME_PROVIDER;
    *name = NULL;
#if defined(NAULA_TEST_HOOKS)
    if (cli_test_forge_repo_for_url(url, &home->account, name)) {
        home->provider = naula_memory_duplicate_text("forge");
        return home->provider != NULL;
    }
    naula_memory_release(home->account);
    naula_memory_release(*name);
    home->account = NULL;
    *name = NULL;
#endif
    cli_url read = cli_read_url(url);
    if (read.names != CLI_URL_A_REPO) {
        return 0;
    }
    home->provider = naula_memory_duplicate_text(read.provider);
    home->host = read.home_host == NULL ? NULL : naula_memory_duplicate_text(read.home_host);
    home->account = cli_format("%.*s", (int)read.account_length, read.account);
    *name = cli_format("%.*s", (int)read.name_length, read.name);
    return home->provider != NULL && home->account != NULL && *name != NULL &&
           (read.home_host == NULL || home->host != NULL);
}
