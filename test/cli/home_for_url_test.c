#include <string.h>

#include "check.h"
#include "cli.h"
#include "naula/memory.h"

typedef struct known_url {
    const char *url;
    const char *provider;
    const char *host;
} known_url;

/** A clone made by hand has whichever url its host offered. */
static void every_url_a_host_offers_names_the_home(void) {
    static const known_url urls[] = {
        {"https://github.com/org/tool.git", "github", NULL},
        {"https://github.com/org/tool", "github", NULL},
        {"git@github.com:org/tool.git", "github", NULL},
        {"ssh://git@github.com/org/tool.git", "github", NULL},
        {"https://codeberg.org/org/tool.git", "forgejo", "codeberg.org"},
        {"git@codeberg.org:org/tool.git", "forgejo", "codeberg.org"},
        {"ssh://git@codeberg.org/org/tool.git", "forgejo", "codeberg.org"},
    };
    for (size_t index = 0; index < sizeof urls / sizeof urls[0]; index++) {
        naula_home home;
        char *name = NULL;
        CHECK(cli_home_for_url(urls[index].url, &home, &name));
        check_text(home.provider, urls[index].provider, urls[index].url);
        CHECK((home.host == NULL) == (urls[index].host == NULL));
        CHECK(home.host == NULL || strcmp(home.host, urls[index].host) == 0);
        check_text(home.account, "org", urls[index].url);
        check_text(name, "tool", urls[index].url);
        naula_home_release(&home);
        naula_memory_release(name);
    }
}

static void a_url_of_another_host_names_none(void) {
    static const char *const urls[] = {"git@forge.example:org/tool.git", "https://github.com/org", "git@github.com:org",
                                       "https://github.com/org/tool/extra"};
    for (size_t index = 0; index < sizeof urls / sizeof urls[0]; index++) {
        naula_home home;
        char *name = NULL;
        CHECK(!cli_home_for_url(urls[index], &home, &name));
        naula_home_release(&home);
        naula_memory_release(name);
    }
}

int main(void) {
    every_url_a_host_offers_names_the_home();
    a_url_of_another_host_names_none();
    return check_summary("home_for_url_test");
}
