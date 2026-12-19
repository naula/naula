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
    "someone@github.com:acme/tool.git",
    "ssh://git@github.com:acme/tool.git",
    "ssh://git@github.com:/acme/tool.git",
    "ssh://git@github.com:22",
    "ssh://git@github.com/acme",
    "ssh://git@github.com",
    "ssh://",
    "git@",
    "git@github.com",
    "github.com:acme/tool.git",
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

int main(void) {
    naula_json_use_allocator();
    every_form_names_its_home();
    any_other_url_names_none();
    return check_summary("home_url_test");
}
