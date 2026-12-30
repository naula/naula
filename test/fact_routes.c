#include "fact_routes.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "provider_github_hooks.h"

#define ITEM_COUNT 8

/** The next of a few buffers in turn, so several items can stand in one call. */
static char *next_item(void) {
    static char items[ITEM_COUNT][1024];
    static size_t next;
    return items[next++ % ITEM_COUNT];
}

void fact_answer(fact_routes *world, const char *path, int status, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    size_t size = (size_t)vsnprintf(NULL, 0, format, arguments) + 1;
    va_end(arguments);
    size_t at = strlen(path) + 1;
    char *held = malloc(at + size);
    CHECK(held != NULL && world->count < sizeof world->routes / sizeof world->routes[0]);
    memcpy(held, path, at);
    va_start(arguments, format);
    vsnprintf(held + at, size, format, arguments);
    va_end(arguments);
    http_route *route = &world->routes[world->count];
    memset(route, 0, sizeof *route);
    route->path = held;
    route->status = status;
    route->body = held + at;
    route->body_length = strlen(route->body);
    route->declared_length = HTTP_ROUTE_BODY_LENGTH;
    world->bodies[world->count++] = held;
}

void fact_person(fact_routes *world, const char *name) {
    char path[128];
    snprintf(path, sizeof path, "/users/%s", name);
    fact_answer(world, path, 200,
                "{\"login\":\"%s\",\"id\":1,\"type\":\"User\",\"html_url\":\"https://git.example/%s\",\"name\":\"%s Example\","
                "\"bio\":null,\"email\":\"secret@example.invalid\"}",
                name, name, name);
}

void fact_organization(fact_routes *world, const char *name) {
    static const char *const kinds[] = {"users", "orgs"};
    for (size_t index = 0; index < 2; index++) {
        char path[128];
        snprintf(path, sizeof path, "/%s/%s", kinds[index], name);
        fact_answer(world, path, 200,
                    "{\"login\":\"%s\",\"id\":2,\"type\":\"Organization\",\"html_url\":\"https://git.example/%s\","
                    "\"name\":null,\"description\":\"The work of %s.\"}",
                    name, name, name);
    }
}

const char *fact_repo(unsigned number, const char *account, const char *name, const char *topics, unsigned stars,
                      const char *who) {
    char *item = next_item();
    snprintf(item, 1024,
             "{\"id\":%u,\"name\":\"%s\",\"owner\":{\"login\":\"%s\"},\"html_url\":\"https://git.example/%s/%s\","
             "\"description\":\"About %s.\",\"fork\":false,\"archived\":false,\"topics\":[%s],\"stargazers_count\":%u%s%s}",
             number, name, account, account, name, name, topics, stars, who[0] == '\0' ? "" : ",", who);
    return item;
}

void fact_repos(fact_routes *world, const char *kind, const char *account, const char *items) {
    char path[160];
    snprintf(path, sizeof path, "/%s/%s/repos?%sper_page=100&page=1", kind, account,
             strcmp(kind, "orgs") == 0 ? "type=public&" : "");
    fact_answer(world, path, 200, "[%s]", items);
}

const char *fact_release(unsigned number, const char *version, const char *published, const char *states,
                         unsigned downloads) {
    char *item = next_item();
    snprintf(item, 1024,
             "{\"id\":%u,\"tag_name\":\"%s\",\"published_at\":%s,%s,\"html_url\":\"https://git.example/releases/%s\","
             "\"assets\":[{\"download_count\":%u},{\"download_count\":1}]}",
             number, version, published, states, version, downloads);
    return item;
}

void fact_releases(fact_routes *world, unsigned number, const char *items) {
    char path[128];
    snprintf(path, sizeof path, "/repositories/%u/releases?per_page=100&page=1", number);
    fact_answer(world, path, 200, "[%s]", items);
    fact_repository(world, number, 200, PUBLIC_REPO);
}

void fact_repository(fact_routes *world, unsigned number, int status, const char *who) {
    char path[128];
    snprintf(path, sizeof path, "/repositories/%u", number);
    fact_answer(world, path, status, "%s", fact_repo(number, "someone", "something", "", 0, who));
}

void fact_say(fact_routes *world, const char *headers) {
    world->routes[world->count - 1].extra_headers = headers;
}

void fact_start(fact_routes *world) {
    world->server = http_fixture_start(world->routes, world->count);
    CHECK(world->server != NULL);
    if (world->server != NULL) {
        char root[64];
        snprintf(root, sizeof root, "http://127.0.0.1:%u", (unsigned)http_fixture_port(world->server));
        naula_github_use_api_root(root);
    }
}

char *fact_stop(fact_routes *world) {
    naula_github_use_api_root(NULL);
    char *log = world->server == NULL ? NULL : http_fixture_stop(world->server);
    for (size_t index = 0; index < world->count; index++) {
        free(world->bodies[index]);
    }
    memset(world, 0, sizeof *world);
    CHECK(log != NULL);
    return log;
}

size_t fact_requests(const char *log) {
    size_t count = 0;
    for (const char *at = log; at != NULL && (at = strstr(at, " HTTP/1.1\r\n")) != NULL; at++) {
        count++;
    }
    return count;
}
