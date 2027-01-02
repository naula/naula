#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "ci_command.h"
#include "ci_tool_place.h"
#include "ci_tool_pins.h"
#include "ci_tools.h"
#include "cli.h"
#include "cli_fixture.h"
#include "disk.h"
#include "download/sha256.h"
#include "hooks.h"
#include "http_fixture.h"
#include "naula/memory.h"

#define NO_ONES_SHA256 "0000000000000000000000000000000000000000000000000000000000000000"

static uint8_t *archive;
static size_t archive_length;
static char archive_sha256[DOWNLOAD_SHA256_HEX_SIZE];

static void take_archive(const char *path) {
    unsigned long error = 0;
    download_sha256 hash;
    naula_memory_release(archive);
    archive = NULL;
    CHECK(disk_file_read(path, &archive, &archive_length, &error) == NAULA_OK);
    download_sha256_start(&hash);
    download_sha256_add(&hash, archive, archive_length);
    download_sha256_hex(&hash, archive_sha256);
}

/** Packs `jdk-1/bin/java`, as the zip a vendor gives for Windows or the tar for elsewhere. */
static void pack(void) {
    char path[1100];
    start_case();
    path_in(path, "jdk-1/bin/java");
    write_text(path, "the java");
#if defined(_WIN32)
    const char *tar[] = {NAULA_CMAKE, "-E", "tar", "cf", "packed", "--format=zip", "jdk-1", NULL};
#else
    const char *tar[] = {NAULA_CMAKE, "-E", "tar", "czf", "packed", "jdk-1", NULL};
#endif
    naula_run_result packed;
    CHECK(run_in(here.folder, tar, NULL, &packed) && packed.exit_code == 0);
    naula_run_result_release(&packed);
    path_in(path, "packed");
    take_archive(path);
}

static void pin_jdk(const http_fixture *server, const char *sha256, const char *folder) {
    char path[1100];
    char line[512];
    snprintf(line, sizeof line, "jdk 1.0 %s %s %s http://127.0.0.1:%u/jdk\n", ci_system_here(), sha256, folder,
             server == NULL ? 1u : (unsigned)http_fixture_port(server));
    path_in(path, "pins.txt");
    write_text(path, line);
}

static naula_status place(int offline, ci_texts *variables, naula_refusal *refusal) {
    char jdk[] = "jdk=1.0";
    char *items[] = {jdk, NULL};
    const ci_texts tools = {items, 1};
    memset(variables, 0, sizeof *variables);
    *refusal = cli_fresh_refusal();
    return ci_tools_place(&tools, offline, variables, refusal);
}

static size_t placed_count(void) {
    char path[1100];
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    path_in(path, "cache/tools");
    CHECK(disk_names(path, &names, &count, &error) == NAULA_OK);
    disk_names_release(names, count);
    return count;
}

static void expect_refusal(int offline, const char *code, const char *detail) {
    ci_texts variables;
    naula_refusal refusal;
    CHECK(place(offline, &variables, &refusal) == NAULA_REFUSED);
    if (strcmp(refusal.code, code) != 0 || strstr(refusal.detail, detail) == NULL) {
        fprintf(stderr, "%s about \"%s\" was wanted: %s: %s\n", code, detail, refusal.code, refusal.detail);
        check_failures++;
    }
    CHECK(placed_count() == 0);
    ci_texts_release(&variables);
}

static void to_slashes(char *text) {
    for (; *text != '\0'; text++) {
        *text = *text == '\\' ? '/' : *text;
    }
}

static void expect_found(ci_texts *variables) {
    char home[1200];
    char search[1200];
    CHECK(variables->count == 2);
    if (variables->count != 2) {
        return;
    }
    snprintf(home, sizeof home, "JAVA_HOME=%s/cache/tools/jdk-%.16s/jdk-1", here.folder, archive_sha256);
    snprintf(search, sizeof search, "PATH=%s/bin", home + strlen("JAVA_HOME="));
    to_slashes(variables->items[0]);
    to_slashes(variables->items[1]);
    to_slashes(home);
    to_slashes(search);
    check_text(variables->items[0], home, "the JDK's home");
    CHECK(strncmp(variables->items[1], search, strlen(search)) == 0);
    CHECK(strlen(variables->items[1]) > strlen(search));
    snprintf(search, sizeof search, "%s/bin/java", variables->items[0] + strlen("JAVA_HOME="));
    CHECK(exists(search));
}

static void an_archive_is_fetched_once_and_found(void) {
    ci_texts variables;
    naula_refusal refusal;
    pack();
    const http_route routes[] = {
        {"/jdk", 503, NULL, "", 0, HTTP_ROUTE_BODY_LENGTH, NULL, NULL, 0, 1},
        {"/jdk", 200, NULL, (const char *)archive, archive_length, HTTP_ROUTE_BODY_LENGTH, NULL, NULL, 0, 1}};
    http_fixture *server = http_fixture_start(routes, 2);
    pin_jdk(server, archive_sha256, "jdk-1/bin");
    expect_refusal(1, "ci-tool-not-fetched", "jdk 1.0");
    naula_status status = place(0, &variables, &refusal);
    if (status != NAULA_OK) {
        fprintf(stderr, "%s: %s\n", refusal.code, refusal.detail);
    }
    CHECK(status == NAULA_OK);
    expect_found(&variables);
    ci_texts_release(&variables);
    free(http_fixture_stop(server));
    CHECK(place(1, &variables, &refusal) == NAULA_OK);
    expect_found(&variables);
    ci_texts_release(&variables);
    CHECK(placed_count() == 1);
}

static void nothing_but_the_pinned_archive_is_placed(void) {
    pack();
    const http_route routes[] = {
        {"/jdk", 200, NULL, (const char *)archive, archive_length, HTTP_ROUTE_BODY_LENGTH, NULL, NULL, 0, 2}};
    http_fixture *server = http_fixture_start(routes, 1);
    pin_jdk(server, NO_ONES_SHA256, "jdk-1/bin");
    expect_refusal(0, "ci-tool-not-the-pinned", archive_sha256);
    pin_jdk(server, archive_sha256, "jdk-2/bin");
    expect_refusal(0, "ci-tool-not-unpacked", "no folder of its programs");
    pin_jdk(server, archive_sha256, "jdk-1/bin");
    expect_refusal(0, "ci-tool-unfetched", "404");
    free(http_fixture_stop(server));
}

static void what_tar_cannot_read_is_refused(void) {
    char path[1100];
    pack();
    path_in(path, "packed");
    write_text(path, "no archive at all");
    take_archive(path);
    const http_route routes[] = {
        {"/jdk", 200, NULL, (const char *)archive, archive_length, HTTP_ROUTE_BODY_LENGTH, NULL, NULL, 0, 0}};
    http_fixture *server = http_fixture_start(routes, 1);
    pin_jdk(server, archive_sha256, "jdk-1/bin");
    expect_refusal(0, "ci-tool-not-unpacked", "the archive of jdk 1.0");
    free(http_fixture_stop(server));
}

static int ends_with(const char *text, const char *end) {
    size_t length = strlen(text);
    return length >= strlen(end) && strcmp(text + length - strlen(end), end) == 0;
}

static void every_pin_names_one_archive_by_its_hash(void) {
    const ci_tool_pin *pin = NULL;
    size_t count = 0;
    start_case();
    for (; (pin = ci_tool_pin_at(count)) != NULL; count++) {
        int is_right = ci_tools_is_version(pin->version) && download_sha256_is_hex(pin->sha256) &&
                       strncmp(pin->url, "https://", 8) == 0 && ci_tool_pin_find(pin->tool, pin->version, pin->system) == pin &&
                       (strcmp(pin->tool, "jdk") != 0 || ends_with(pin->folder, "/bin"));
        if (!is_right) {
            fprintf(stderr, "the pin of %s %s for %s is wrong or there twice\n", pin->tool, pin->version, pin->system);
            check_failures++;
        }
    }
    CHECK(count > 0);
}

int main(void) {
    download_allow_plain_http(1);
    every_pin_names_one_archive_by_its_hash();
    an_archive_is_fetched_once_and_found();
    nothing_but_the_pinned_archive_is_placed();
    what_tar_cannot_read_is_refused();
    naula_memory_release(archive);
    return check_failures == 0 ? 0 : 1;
}
