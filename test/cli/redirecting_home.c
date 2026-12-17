#include "redirecting_home.h"

#include <stdio.h>
#include <string.h>

#include "cli_fixture.h"
#include "http_fixture.h"
#include "naula/memory.h"

#define SERVICE "/info/refs?service=git-receive-pack"

static const http_route routes[] = {
    {"/home" SERVICE, 302, "Location: /elsewhere" SERVICE "\r\n", "", 0, HTTP_ROUTE_BODY_LENGTH, NULL, NULL, 0, 0},
};
static http_fixture *server;
static char address[80];

void redirecting_home_start(const char *folder) {
    char url[1100];
    char config[2400];
    forge_url(folder, url);
    server = http_fixture_start(routes, sizeof routes / sizeof routes[0]);
    if (server == NULL) {
        return;
    }
    snprintf(address, sizeof address, "127.0.0.1:%u/home", (unsigned)http_fixture_port(server));
    snprintf(config, sizeof config,
             "[user]\n\tname = Fixture\n\temail = fixture@example.invalid\n[core]\n\tlongpaths = true\n"
             "[init]\n\tdefaultBranch = main\n[http]\n\tfollowRedirects = true\n"
             "[http \"http://%s\"]\n\tfollowRedirects = true\n"
             "[url \"http://someone:hunter2@%s\"]\n\tpushInsteadOf = %s\n",
             address, address, url);
    configure_git(config);
}

void redirecting_home_stop(const char *label) {
    char *asked = server == NULL ? NULL : http_fixture_stop(server);
    server = NULL;
    expect_text(asked == NULL ? "" : asked, "GET /home" SERVICE, 1, label);
    expect_text(asked == NULL ? "" : asked, "/elsewhere", 0, label);
    expect_output(address, 1, label);
    expect_output("hunter2", 0, label);
    naula_memory_release(asked);
}
