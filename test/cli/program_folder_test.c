#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "check.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"
#include "wide_path.h"

#if defined(_WIN32)
#define PROBE_NAME "probe.exe"
#else
#define PROBE_NAME "probe"
#endif

/** Letters of two scripts and a space, as UTF-8. */
#define FOLDER_NAME "pr\xC3\xB6gram f\xC3\xB6lder \xD0\xB6"

static const char *const scratch = NAULA_TEST_SCRATCH "/program-folder";

static void reset_scratch(void) {
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    naula_refusal refusal = cli_fresh_refusal();
    disk_tree_remove(NAULA_TEST_SCRATCH, "program-folder", &reason, &error);
    CHECK(cli_make_folders(NAULA_TEST_SCRATCH "/program-folder/" FOLDER_NAME, &refusal) == NAULA_OK);
    CHECK(cli_make_folders(NAULA_TEST_SCRATCH "/program-folder/links", &refusal) == NAULA_OK);
}

static void copy_probe(const char *to) {
#if defined(_WIN32)
    wchar_t *wide_from = NULL;
    wchar_t *wide_to = NULL;
    CHECK(wide_path(NAULA_PROBE, &wide_from) == NAULA_OK && wide_path(to, &wide_to) == NAULA_OK);
    CHECK(CopyFileW(wide_from, wide_to, FALSE));
    naula_memory_release(wide_from);
    naula_memory_release(wide_to);
#else
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(cli_read_file(NAULA_PROBE, &bytes, &length, &refusal) == NAULA_OK);
    FILE *file = fopen(to, "wb");
    CHECK(file != NULL && fwrite(bytes, 1, length, file) == length);
    CHECK(file != NULL && fclose(file) == 0);
    CHECK(chmod(to, 0755) == 0);
    naula_memory_release(bytes);
#endif
}

/** 1 when the file link could be made; Windows lets only some users make one. */
static int link_file(const char *target, const char *link) {
#if defined(_WIN32)
    wchar_t *wide_target = NULL;
    wchar_t *wide_link = NULL;
    CHECK(wide_path(target, &wide_target) == NAULA_OK && wide_path(link, &wide_link) == NAULA_OK);
    int made = CreateSymbolicLinkW(wide_link, wide_target, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0;
    naula_memory_release(wide_target);
    naula_memory_release(wide_link);
    return made;
#else
    return symlink(target, link) == 0;
#endif
}

static void expect_folder(const char *program, const char *wanted, const char *label) {
    const char *arguments[] = {program, NULL};
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    if (naula_run(arguments, NULL, NULL, &result, &refusal) != NAULA_OK) {
        check_text(refusal.detail, "a run", label);
        return;
    }
    CHECK(result.exit_code == 0);
    check_text(result.output, wanted, label);
    naula_run_result_release(&result);
}

int main(void) {
    reset_scratch();
    const char *folder = NAULA_TEST_SCRATCH "/program-folder/" FOLDER_NAME;
    const char *program = NAULA_TEST_SCRATCH "/program-folder/" FOLDER_NAME "/" PROBE_NAME;
    copy_probe(program);
    char *real = NULL;
    unsigned long error = 0;
    CHECK(disk_real_folder(folder, &real, &error) == NAULA_OK);
    for (char *cursor = real; cursor != NULL && *cursor != '\0'; cursor++) {
        *cursor = *cursor == '\\' ? '/' : *cursor;
    }
    expect_folder(program, real, "started by its path");
    CHECK(disk_link_make(scratch, "linked", folder, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    expect_folder(NAULA_TEST_SCRATCH "/program-folder/linked/" PROBE_NAME, real, "started through a linked folder");
    if (link_file(program, NAULA_TEST_SCRATCH "/program-folder/links/" PROBE_NAME)) {
        expect_folder(NAULA_TEST_SCRATCH "/program-folder/links/" PROBE_NAME, real, "started through a link to it");
    } else {
        puts("program_folder_test: this user may make no link to a file, so that case was left out");
    }
    naula_memory_release(real);
    return check_summary("program_folder_test");
}
