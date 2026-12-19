#include <string.h>

#include "check.h"
#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"

typedef struct url_case {
    const char *url;
    const char *provider;
    const char *host;
    const char *account;
    const char *name;
} url_case;

static const url_case homes[] = {
    {"https://github.com/acme/tool", "github", NULL, "acme", "tool"},
    {"https://github.com/acme/tool.git", "github", NULL, "acme", "tool"},
    {"https://codeberg.org/acme/tool.git", "forgejo", "codeberg.org", "acme", "tool"},
    {"git@github.com:acme/tool.git", "github", NULL, "acme", "tool"},
    {"git@github.com:acme/tool", "github", NULL, "acme", "tool"},
    {"git@codeberg.org:acme/tool.git", "forgejo", "codeberg.org", "acme", "tool"},
    {"ssh://git@github.com/acme/tool.git", "github", NULL, "acme", "tool"},
    {"ssh://github.com/acme/tool", "github", NULL, "acme", "tool"},
    {"ssh://git@codeberg.org/acme/tool.git", "forgejo", "codeberg.org", "acme", "tool"},
    {"ssh://git@codeberg.org:22/acme/tool.git", "forgejo", "codeberg.org", "acme", "tool"},
    {"ssh://someone@github.com:22/acme/to.ol", "github", NULL, "acme", "to.ol"},
    {"https://me@github.com/acme/tool.git", "github", NULL, "acme", "tool"},
    {"https://me:secret@github.com/acme/tool.git", "github", NULL, "acme", "tool"},
    {"https://me%40host.invalid:secret@codeberg.org/acme/tool", "forgejo", "codeberg.org", "acme", "tool"},
    {"https://github.com/acme/tool/", "github", NULL, "acme", "tool"},
    {"https://github.com/acme/tool.git/", "github", NULL, "acme", "tool"},
    {"http://github.com/acme/tool", "github", NULL, "acme", "tool"},
    {"http://codeberg.org:80/acme/tool", "forgejo", "codeberg.org", "acme", "tool"},
    {"git://github.com/acme/tool.git", "github", NULL, "acme", "tool"},
    {"git://github.com:9418/acme/tool.git", "github", NULL, "acme", "tool"},
    {"https://www.github.com/acme/tool", "github", NULL, "acme", "tool"},
    {"https://www.codeberg.org/acme/tool", "forgejo", "codeberg.org", "acme", "tool"},
    {"https://GitHub.com/Acme/Tool", "github", NULL, "Acme", "Tool"},
    {"git@Codeberg.org:acme/tool.git", "forgejo", "codeberg.org", "acme", "tool"},
    {"https://github.com./acme/tool", "github", NULL, "acme", "tool"},
    {"https://github.com:443/acme/tool.git", "github", NULL, "acme", "tool"},
    {"org-123@github.com:acme/tool.git", "github", NULL, "acme", "tool"},
    {"github.com:acme/tool.git", "github", NULL, "acme", "tool"},
    {"git@github.com:/acme/tool.git", "github", NULL, "acme", "tool"},
    {"ssh://git@ssh.github.com:443/acme/tool.git", "github", NULL, "acme", "tool"},
    {"ssh://git@ssh.github.com:22/acme/tool.git", "github", NULL, "acme", "tool"},
    {"git@ssh.github.com:acme/tool.git", "github", NULL, "acme", "tool"},
    {"git+ssh://git@github.com/acme/tool.git", "github", NULL, "acme", "tool"},
    {"ssh+git://git@github.com/acme/tool.git", "github", NULL, "acme", "tool"},
};

static const char *const strangers[] = {
    "https://github.com/acme",
    "https://github.com/acme/tool/extra",
    "https://host.invalid/acme/tool.git",
    "git@host.invalid:acme/tool.git",
    "ssh://git@host.invalid/acme/tool.git",
    "git@github.com.host.invalid:acme/tool.git",
    "ssh://git@github.com.host.invalid/acme/tool.git",
    "ssh://github.com@host.invalid/acme/tool.git",
    "ssh://git@host.invalid/@github.com/acme/tool",
    "git@github.com:tool.git",
    "git@github.com:acme/",
    "git@github.com:/tool",
    "git@github.com:acme/group/tool.git",
    "git@github.com/acme/tool.git",
    "ssh://git@github.com:acme/tool.git",
    "ssh://git@github.com:/acme/tool.git",
    "ssh://git@github.com:22",
    "ssh://git@github.com/acme",
    "ssh://git@github.com",
    "ssh://",
    "git@",
    "git@github.com",
    "https://github.com.example.org/acme/tool",
    "https://notgithub.com/acme/tool",
    "https://gist.github.com/acme/tool",
    "https://github.com@host.invalid/acme/tool",
    "https://github.com:secret@host.invalid/acme/tool",
    "https://host.invalid/@github.com/acme/tool",
    "https://host.invalid?@github.com/acme/tool",
    "https://host.invalid#@github.com/acme/tool",
    "https://host.invalid\\@github.com/acme/tool",
    "ssh://host.invalid%2F@github.com/acme/tool",
    "git@host.invalid:me@github.com/acme/tool",
    "github.com@host.invalid:acme/tool",
    "https://me@host.invalid:secret@github.com/acme/tool",
    "https://github.com:8443/acme/tool",
    "https://github.com:22/acme/tool",
    "https://github.com:/acme/tool",
    "http://github.com:443/acme/tool",
    "ssh://git@github.com:443/acme/tool",
    "ssh://git@github.com:2222/acme/tool",
    "ssh://git@codeberg.org:443/acme/tool",
    "ssh://git@www.codeberg.org/acme/tool",
    "https://ssh.github.com/acme/tool",
    "https://ssh.github.com:443/acme/tool",
    "git@ssh.codeberg.org:acme/tool",
    "https://github.com//acme/tool",
    "https://github.com/acme/tool//",
    "https://github.com/acme/../tool",
    "https://github.com/acme/..",
    "https://github.com/acme/tool?ref=main",
    "https://github.com/acme/to%6Fl",
    "https://github.com\\acme/tool",
    "ftp://github.com/acme/tool",
    "ext::https://github.com/acme/tool",
    "file://github.com/acme/tool",
    "github.com/acme/tool",
    "/srv/github.com:acme/tool",
    "[git@github.com:22]:acme/tool",
    "",
};

static const char *shown(const char *text) {
    return text == NULL ? "(none)" : text;
}

static void every_form_names_its_home(void) {
    for (size_t index = 0; index < sizeof homes / sizeof homes[0]; index++) {
        const url_case *item = &homes[index];
        naula_home home;
        char *name = NULL;
        CHECK(cli_home_for_url(item->url, &home, &name));
        check_text(shown(home.provider), item->provider, item->url);
        check_text(shown(home.host), shown(item->host), item->url);
        check_text(shown(home.account), item->account, item->url);
        check_text(shown(name), item->name, item->url);
        naula_home_release(&home);
        naula_memory_release(name);
    }
}

static void any_other_url_names_none(void) {
    for (size_t index = 0; index < sizeof strangers / sizeof strangers[0]; index++) {
        naula_home home;
        char *name = NULL;
        if (cli_home_for_url(strangers[index], &home, &name)) {
            fprintf(stderr, "%s is taken for %s/%s at %s\n", strangers[index], shown(home.account), shown(name),
                    shown(home.provider));
            check_failures++;
        }
        naula_home_release(&home);
        naula_memory_release(name);
    }
}

typedef struct told_case {
    const char *url;
    const char *shown;
    const char *fault;
} told_case;

static const char HOST_NOT_READ[] = "naula reads no host from a url of this form";
#define OTHER_FORM_AT(host)                                                                                            \
    "naula knows the host " host ", but reads a repo there only from <account>/<name>, at a port where that host serves git"

static const told_case told[] = {
    {"https://me:secret@host.invalid/acme/tool", "https://host.invalid/acme/tool", "naula knows no host host.invalid"},
    {"https://github.com:secret@host.invalid/a/b", "https://host.invalid/a/b", "naula knows no host host.invalid"},
    {"https://me:se'cret@host.invalid/acme/tool", "https://host.invalid/acme/tool", "naula knows no host host.invalid"},
    {"git@github-work:acme/tool", "git@github-work:acme/tool", "naula knows no host github-work"},
    {"https://me:secret@GitHub.com:8443/acme/tool", "https://GitHub.com:8443/acme/tool", OTHER_FORM_AT("GitHub.com")},
    {"https://github.com/acme/tool/tree", "https://github.com/acme/tool/tree", OTHER_FORM_AT("github.com")},
    {"https://ssh.github.com/acme/tool", "https://ssh.github.com/acme/tool", OTHER_FORM_AT("ssh.github.com")},
    {"ftp://me:secret@github.com/acme/tool", "ftp://github.com/acme/tool", OTHER_FORM_AT("github.com")},
    {"https://host.invalid?:secret@github.com/acme/tool", "https://github.com/acme/tool", HOST_NOT_READ},
    {"https://sec#ret@github.com/acme/tool", "https://github.com/acme/tool", HOST_NOT_READ},
    {"https://me@host.invalid:secret@github.com/acme/tool", "https://github.com/acme/tool", HOST_NOT_READ},
    {"https://github%2Ecom/acme/tool", "https://github%2Ecom/acme/tool", HOST_NOT_READ},
    {"ext::https://me:secret@github.com/acme/tool", "ext::https://github.com/acme/tool", HOST_NOT_READ},
    {"ssh://git@[::1]/acme/tool", "ssh://[::1]/acme/tool", HOST_NOT_READ},
    {"/srv/tool.git", "/srv/tool.git", "it is a place on a disk, which does not say whose repo it is"},
    {"F:/tool.git", "F:/tool.git", "it is a place on a disk, which does not say whose repo it is"},
    {"naula::git:0123", "naula::git:0123", "it names no place"},
};

static void what_is_said_of_a_stranger_is_true_and_shows_no_credential(void) {
    for (size_t index = 0; index < sizeof told / sizeof told[0]; index++) {
        cli_url read = cli_read_url(told[index].url);
        char *text = cli_url_shown(told[index].url);
        char *fault = cli_url_fault(&read);
        check_text(shown(text), told[index].shown, told[index].url);
        check_text(shown(fault), told[index].fault, told[index].url);
        naula_memory_release(fault);
        naula_memory_release(text);
    }
}

int main(void) {
    naula_json_use_allocator();
    what_is_said_of_a_stranger_is_true_and_shows_no_credential();
    every_form_names_its_home();
    any_other_url_names_none();
    return check_summary("home_url_test");
}
