#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "spisor/allocation.h"
#include "spisor/file.h"
#include "../src/file_replacement.h"
#include "../src/prepared_undo.h"
#include "../src/set_aside.h"
#include "../src/wide_path.h"
#include "../src/windows_file.h"
#include "links.h"
#include "temporary_entries.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define NON_ASCII_NAME SPISOR_SCRATCH_PATH "/caf\xc3\xa9-\xe6\x97\xa5\xe6\x9c\xac.txt"
#define CONTENT "round trip"
#define WRITERS 8
#define SHARED_LOGS 500

static int write_fixture(const char *utf8_path, const char *content) {
#if defined(_WIN32)
    wchar_t wide_path[1024];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8_path, -1, wide_path, 1024) == 0) {
        return 0;
    }
    FILE *file = _wfopen(wide_path, L"wb");
#else
    FILE *file = fopen(utf8_path, "wb");
#endif
    if (file == NULL) {
        return 0;
    }
    size_t written = fwrite(content, 1, strlen(content), file);
    return fclose(file) == 0 && written == strlen(content);
}

static void a_directory_exists(void) {
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH) == SPISOR_FILE_PRESENT);
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/") == SPISOR_FILE_PRESENT);
}

static void a_missing_file_does_not(void) {
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/missing.json") != SPISOR_FILE_PRESENT);
    CHECK(spisor_probe_file("") != SPISOR_FILE_PRESENT);
    size_t length = 7;
    CHECK(spisor_read_file_reporting(SPISOR_SCRATCH_PATH "/missing.json", &length,
                                     &(spisor_read_outcome){SPISOR_READ_FAILED}) == NULL);
}

static void a_directory_is_not_readable(void) {
    size_t length = 0;
    uint8_t *bytes = spisor_read_file_reporting(SPISOR_SCRATCH_PATH, &length,
                                                &(spisor_read_outcome){SPISOR_READ_FAILED});
    CHECK(bytes == NULL);
    spisor_memory_release(bytes);
}

static void a_non_ascii_name_round_trips(void) {
    CHECK(write_fixture(NON_ASCII_NAME, CONTENT));
    CHECK(spisor_probe_file(NON_ASCII_NAME) == SPISOR_FILE_PRESENT);
    size_t length = 0;
    uint8_t *bytes = spisor_read_file_reporting(NON_ASCII_NAME, &length, &(spisor_read_outcome){SPISOR_READ_FAILED});
    CHECK(bytes != NULL);
    CHECK(length == strlen(CONTENT));
    if (bytes != NULL) {
        check_text((const char *)bytes, CONTENT, "non-ASCII file content");
    }
    spisor_memory_release(bytes);
}

static void an_empty_file_reads_as_empty(void) {
    const char *path = SPISOR_SCRATCH_PATH "/empty.txt";
    CHECK(write_fixture(path, ""));
    size_t length = 9;
    uint8_t *bytes = spisor_read_file_reporting(path, &length, &(spisor_read_outcome){SPISOR_READ_FAILED});
    CHECK(bytes != NULL);
    CHECK(length == 0);
    spisor_memory_release(bytes);
}

static void read_back_equals(const char *path, const char *expected) {
    size_t length = 0;
    uint8_t *bytes = spisor_read_file_reporting(path, &length, &(spisor_read_outcome){SPISOR_READ_FAILED});
    CHECK(bytes != NULL);
    if (bytes != NULL) {
        CHECK(length == strlen(expected));
        check_text((const char *)bytes, expected, path);
    }
    spisor_memory_release(bytes);
}

static void make_directories_creates_nested(void) {
    const char *nested = SPISOR_SCRATCH_PATH "/a/b/c\xc3\xa9";
    CHECK(spisor_make_directories(nested) == SPISOR_OK);
    CHECK(spisor_probe_file(nested) == SPISOR_FILE_PRESENT);
    CHECK(spisor_make_directories(nested) == SPISOR_OK);
}

static void append_creates_then_appends(void) {
    const char *path = SPISOR_SCRATCH_PATH "/appended.log";
    remove(path);
    CHECK(spisor_append_file(path, (const uint8_t *)"x\n", 2) == SPISOR_OK);
    CHECK(spisor_append_file(path, (const uint8_t *)"y\n", 2) == SPISOR_OK);
    read_back_equals(path, "x\ny\n");
}

static void replace_overwrites_existing(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/replace";
    const char *path = SPISOR_SCRATCH_PATH "/replace/settings.json";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    CHECK(spisor_replace_file(path, (const uint8_t *)"old", 3) == SPISOR_OK);
    CHECK(spisor_replace_file(path, (const uint8_t *)"new", 3) == SPISOR_OK);
    read_back_equals(path, "new");
    CHECK(count_temporary_entries(directory) == 0);
}

static void replace_into_missing_directory_fails(void) {
    const char *path = SPISOR_SCRATCH_PATH "/no-such-directory/settings.json";
    CHECK(spisor_replace_file(path, (const uint8_t *)"new", 3) != SPISOR_OK);
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/no-such-directory") != SPISOR_FILE_PRESENT);
}

static void replace_through_a_link_changes_the_target_and_keeps_the_link(void) {
    const char *real_directory = SPISOR_SCRATCH_PATH "/link-real";
    const char *home_directory = SPISOR_SCRATCH_PATH "/link-home";
    const char *target = SPISOR_SCRATCH_PATH "/link-real/settings.json";
    const char *link = SPISOR_SCRATCH_PATH "/link-home/settings.json";
    CHECK(spisor_make_directories(real_directory) == SPISOR_OK);
    CHECK(spisor_make_directories(home_directory) == SPISOR_OK);
    CHECK(write_fixture(target, "old"));
    if (!create_link_or_skip(link, target)) {
        return;
    }
    CHECK(spisor_replace_file(link, (const uint8_t *)"new", 3) == SPISOR_OK);
    CHECK(is_link(link));
    read_back_equals(target, "new");
    read_back_equals(link, "new");
    CHECK(spisor_probe_file(link) == SPISOR_FILE_PRESENT);
    CHECK(count_temporary_entries(real_directory) == 0);
    CHECK(count_temporary_entries(home_directory) == 0);
}

static void replace_through_a_dangling_link_is_refused(void) {
    const char *home_directory = SPISOR_SCRATCH_PATH "/dangling-home";
    const char *link = SPISOR_SCRATCH_PATH "/dangling-home/settings.json";
    CHECK(spisor_make_directories(home_directory) == SPISOR_OK);
    if (!create_link_or_skip(link, "no-such-target.json")) {
        return;
    }
    CHECK(spisor_replace_file(link, (const uint8_t *)"new", 3) != SPISOR_OK);
    CHECK(is_link(link));
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/dangling-home/no-such-target.json") != SPISOR_FILE_PRESENT);
    CHECK(count_temporary_entries(home_directory) == 0);
}

static void a_private_replace_never_writes_through_a_link(void) {
    const char *real_directory = SPISOR_SCRATCH_PATH "/private-link-real";
    const char *home_directory = SPISOR_SCRATCH_PATH "/private-link-home";
    const char *target = SPISOR_SCRATCH_PATH "/private-link-real/secrets.json";
    const char *link = SPISOR_SCRATCH_PATH "/private-link-home/secrets.json";
    CHECK(spisor_make_directories(real_directory) == SPISOR_OK);
    CHECK(spisor_make_directories(home_directory) == SPISOR_OK);
    CHECK(write_fixture(target, "old"));
    int out_of_memory = 1;
    CHECK(spisor_is_link(target, &out_of_memory) == 0 && out_of_memory == 0);
    if (!create_link_or_skip(link, target)) {
        return;
    }
    CHECK(spisor_is_link(link, &out_of_memory) == 1 && out_of_memory == 0);
    CHECK(spisor_replace_private_file(link, (const uint8_t *)"new", 3) != SPISOR_OK);
    CHECK(is_link(link));
    read_back_equals(target, "old");
    CHECK(count_temporary_entries(real_directory) == 0);
    CHECK(count_temporary_entries(home_directory) == 0);
}

#if !defined(_WIN32)
static int mode_of(const char *path) {
    struct stat status;
    return stat(path, &status) == 0 ? (int)(status.st_mode & 07777) : -1;
}

static void replace_keeps_the_permission_bits(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/modes";
    const char *target = SPISOR_SCRATCH_PATH "/modes/secrets.json";
    const char *link = SPISOR_SCRATCH_PATH "/modes/secrets-link.json";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    CHECK(write_fixture(target, "old"));
    CHECK(chmod(target, 0600) == 0);
    CHECK(spisor_replace_file(target, (const uint8_t *)"direct", 6) == SPISOR_OK);
    CHECK(mode_of(target) == 0600);
    CHECK(create_link(link, target) == 1);
    CHECK(spisor_replace_file(link, (const uint8_t *)"linked", 6) == SPISOR_OK);
    CHECK(mode_of(target) == 0600);
    read_back_equals(target, "linked");
}

static void private_replace_creates_and_keeps_an_owner_only_file(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/private";
    const char *path = SPISOR_SCRATCH_PATH "/private/secrets.json";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    remove(path);
    mode_t previous = umask(0);
    CHECK(spisor_replace_private_file(path, (const uint8_t *)"first", 5) == SPISOR_OK);
    CHECK(mode_of(path) == 0600);
    CHECK(chmod(path, 0644) == 0);
    CHECK(spisor_replace_private_file(path, (const uint8_t *)"second", 6) == SPISOR_OK);
    CHECK(mode_of(path) == 0600);
    umask(previous);
    read_back_equals(path, "second");
    CHECK(count_temporary_entries(directory) == 0);
}

static int replacement_mode(const char *target, int owner_only) {
    spisor_prepared_path temporary;
    int out_of_memory;
    FILE *file = spisor_open_replacement(target, owner_only, &temporary, &out_of_memory);
    if (file == NULL) {
        return -1;
    }
    int mode = mode_of(temporary.path);
    fclose(file);
    spisor_remove_prepared_file(&temporary);
    spisor_release_prepared_path(&temporary);
    return mode;
}

static void a_replacement_carries_its_final_mode_before_any_byte_is_written(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/replacement-modes";
    const char *existing = SPISOR_SCRATCH_PATH "/replacement-modes/existing.json";
    const char *absent = SPISOR_SCRATCH_PATH "/replacement-modes/absent.json";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    remove(absent);
    CHECK(write_fixture(existing, "old"));
    CHECK(chmod(existing, 0640) == 0);
    mode_t previous = umask(0);
    CHECK(replacement_mode(existing, 0) == 0640);
    CHECK(replacement_mode(existing, 1) == 0600);
    CHECK(replacement_mode(absent, 1) == 0600);
    CHECK(replacement_mode(absent, 0) == 0666);
    umask(022);
    CHECK(replacement_mode(absent, 0) == 0644);
    umask(previous);
    CHECK(count_temporary_entries(directory) == 0);
}
#endif

static void private_replace_writes_the_bytes(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/private-bytes";
    const char *path = SPISOR_SCRATCH_PATH "/private-bytes/secrets.json";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    CHECK(spisor_replace_private_file(path, (const uint8_t *)"old", 3) == SPISOR_OK);
    CHECK(spisor_replace_private_file(path, (const uint8_t *)"new", 3) == SPISOR_OK);
    read_back_equals(path, "new");
    CHECK(count_temporary_entries(directory) == 0);
}

#if defined(_WIN32)
/** Copies System32's ping.exe to path and starts it waiting about four seconds, so path runs as an image. */
static int run_image_at(const char *path, PROCESS_INFORMATION *information) {
    wchar_t system[MAX_PATH];
    wchar_t source[MAX_PATH + 16];
    wchar_t wide[1024];
    UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (length == 0 || MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024) == 0) {
        return 0;
    }
    swprintf(source, MAX_PATH + 16, L"%ls\\ping.exe", system);
    if (!CopyFileW(source, wide, FALSE)) {
        return 0;
    }
    wchar_t line[1200];
    swprintf(line, 1200, L"\"%ls\" -n 5 127.0.0.1", wide);
    STARTUPINFOW startup;
    memset(&startup, 0, sizeof startup);
    startup.cb = sizeof startup;
    return CreateProcessW(wide, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, information) != 0;
}

static void replace_sets_a_running_image_aside_and_takes_its_place(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/running-image";
    const char *path = SPISOR_SCRATCH_PATH "/running-image/shim.exe";
    const char *aside = SPISOR_SCRATCH_PATH "/running-image/shim.exe.old";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    PROCESS_INFORMATION information;
    CHECK(run_image_at(path, &information));
    CHECK(spisor_replace_file(path, (const uint8_t *)"new shim", 8) == SPISOR_OK);
    read_back_equals(path, "new shim");
    CHECK(spisor_probe_file(aside) == SPISOR_FILE_PRESENT);
    CHECK(WaitForSingleObject(information.hProcess, 0) == WAIT_TIMEOUT);
    TerminateProcess(information.hProcess, 0);
    WaitForSingleObject(information.hProcess, 10000);
    CloseHandle(information.hThread);
    CloseHandle(information.hProcess);
    CHECK(count_temporary_entries(directory) == 0);
}

static uint8_t *bytes_of_ping(size_t *length) {
    char system[MAX_PATH];
    char ping[MAX_PATH + 16];
    UINT used = GetSystemDirectoryA(system, MAX_PATH);
    snprintf(ping, sizeof ping, "%.*s\\ping.exe", (int)used, system);
    return spisor_read_file_reporting(ping, length, &(spisor_read_outcome){SPISOR_READ_FAILED});
}

static void stop_image(PROCESS_INFORMATION *information) {
    TerminateProcess(information->hProcess, 0);
    WaitForSingleObject(information->hProcess, 10000);
    CloseHandle(information->hThread);
    CloseHandle(information->hProcess);
}

static void sets_two_running_images_aside_in_turn_and_removes_both_once_they_exit(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/running-twice";
    const char *path = SPISOR_SCRATCH_PATH "/running-twice/shim.exe";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    CHECK(spisor_remove_set_aside(path) == 0);
    PROCESS_INFORMATION first;
    CHECK(run_image_at(path, &first));
    size_t length = 0;
    uint8_t *ping = bytes_of_ping(&length);
    CHECK(ping != NULL && spisor_replace_file(path, ping, length) == SPISOR_OK);
    wchar_t wide[1024];
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024);
    wchar_t line[1200];
    swprintf(line, 1200, L"\"%ls\" -n 5 127.0.0.1", wide);
    STARTUPINFOW startup;
    memset(&startup, 0, sizeof startup);
    startup.cb = sizeof startup;
    PROCESS_INFORMATION second;
    CHECK(CreateProcessW(wide, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &second) != 0);
    CHECK(spisor_replace_file(path, (const uint8_t *)"third shim", 10) == SPISOR_OK);
    read_back_equals(path, "third shim");
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/running-twice/shim.exe.old") == SPISOR_FILE_PRESENT);
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/running-twice/shim.exe.old-1") == SPISOR_FILE_PRESENT);
    CHECK(spisor_remove_set_aside(path) == 2);
    stop_image(&second);
    stop_image(&first);
    CHECK(spisor_remove_set_aside(path) == 0);
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/running-twice/shim.exe.old") != SPISOR_FILE_PRESENT);
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/running-twice/shim.exe.old-1") != SPISOR_FILE_PRESENT);
    spisor_memory_release(ping);
}

typedef struct looking {
    const wchar_t *path;
    volatile LONG is_over;
    long looks;
    long missed;
} looking;

static DWORD WINAPI look_until_over(LPVOID given) {
    looking *look = given;
    while (!look->is_over) {
        look->missed += GetFileAttributesW(look->path) == INVALID_FILE_ATTRIBUTES;
        look->looks++;
    }
    return 0;
}

static int start_image(const wchar_t *path, PROCESS_INFORMATION *information) {
    wchar_t line[1200];
    STARTUPINFOW startup;
    swprintf(line, 1200, L"\"%ls\" -n 5 127.0.0.1", path);
    memset(&startup, 0, sizeof startup);
    startup.cb = sizeof startup;
    return CreateProcessW(path, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, information) != 0;
}

static void a_running_image_never_leaves_its_name_while_it_is_replaced(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/never-missing";
    const char *path = SPISOR_SCRATCH_PATH "/never-missing/shim.exe";
    wchar_t wide[1024];
    size_t length = 0;
    uint8_t *ping = bytes_of_ping(&length);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024);
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    CHECK(ping != NULL && spisor_replace_file(path, ping, length) == SPISOR_OK);
    looking look = {wide, 0, 0, 0};
    HANDLE thread = CreateThread(NULL, 0, look_until_over, &look, 0, NULL);
    for (int round = 0; round < 40; round++) {
        PROCESS_INFORMATION image;
        CHECK(start_image(wide, &image));
        CHECK(spisor_replace_file(path, ping, length) == SPISOR_OK);
        stop_image(&image);
        CHECK(spisor_remove_set_aside(path) == 0);
    }
    InterlockedExchange(&look.is_over, 1);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    if (look.missed > 0) {
        fprintf(stderr, "%ld of %ld looks found no file\n", look.missed, look.looks);
    }
    CHECK(look.looks > 0 && look.missed == 0);
    spisor_memory_release(ping);
}

static void moves_the_newest_image_set_aside_back_only_when_none_stands(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/none-stands";
    const char *path = SPISOR_SCRATCH_PATH "/none-stands/shim.exe";
    const char *older = SPISOR_SCRATCH_PATH "/none-stands/shim.exe.old-1";
    const char *newer = SPISOR_SCRATCH_PATH "/none-stands/shim.exe.old";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    remove(path);
    CHECK(spisor_is_only_set_aside(path) == SPISOR_REFUSED && spisor_restore_set_aside(path) == SPISOR_REFUSED);
    CHECK(spisor_replace_file(older, (const uint8_t *)"older", 5) == SPISOR_OK);
    Sleep(50);
    CHECK(spisor_replace_file(newer, (const uint8_t *)"newer", 5) == SPISOR_OK);
    CHECK(spisor_is_only_set_aside(path) == SPISOR_OK && spisor_restore_set_aside(path) == SPISOR_OK);
    read_back_equals(path, "newer");
    CHECK(spisor_is_only_set_aside(path) == SPISOR_REFUSED && spisor_restore_set_aside(path) == SPISOR_REFUSED);
    read_back_equals(older, "older");
    CHECK(spisor_remove_set_aside(path) == 0);
}

/** A user's own program that a command took the name of is moved back as it is, though nobody may write in it. */
static void moves_a_program_nobody_may_write_in_onto_its_name(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/kept-program";
    const char *kept = SPISOR_SCRATCH_PATH "/kept-program/tool.exe.kept";
    const char *path = SPISOR_SCRATCH_PATH "/kept-program/tool.exe";
    int out_of_memory = 0;
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
    remove(path);
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    CHECK(spisor_replace_file(kept, (const uint8_t *)"tool", 4) == SPISOR_OK);
    CHECK(SetFileAttributesA(kept, FILE_ATTRIBUTE_READONLY));
    CHECK(spisor_windows_move_over(kept, path, &out_of_memory));
    read_back_equals(path, "tool");
    SetFileAttributesA(kept, FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
}

static DWORD WINAPI close_after_a_moment(LPVOID handle) {
    Sleep(300);
    CloseHandle((HANDLE)handle);
    return 0;
}

static void replaces_a_fresh_executable_held_for_a_moment_after_retrying(void) {
    const char *directory = SPISOR_SCRATCH_PATH "/held-executable";
    const char *path = SPISOR_SCRATCH_PATH "/held-executable/fresh.exe";
    CHECK(spisor_make_directories(directory) == SPISOR_OK);
    CHECK(spisor_replace_file(path, (const uint8_t *)"fresh", 5) == SPISOR_OK);
    wchar_t wide[1024];
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024);
    HANDLE scanner = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(scanner != INVALID_HANDLE_VALUE);
    HANDLE thread = CreateThread(NULL, 0, close_after_a_moment, scanner, 0, NULL);
    CHECK(spisor_replace_file(path, (const uint8_t *)"replaced", 8) == SPISOR_OK);
    WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
    read_back_equals(path, "replaced");
    CHECK(spisor_probe_file(SPISOR_SCRATCH_PATH "/held-executable/fresh.exe.old") != SPISOR_FILE_PRESENT);
}
#endif

#if defined(_WIN32)
#define REPLACED SPISOR_SCRATCH_PATH "/being-replaced.txt"

static HANDLE replacing_halted;

/** Writes the replacement of target, which is taken away, under the name a writer gives it, freed. */
static char *written_replacement_of(const char *target) {
    int out_of_memory;
    spisor_prepared_path prepared;
    CHECK(spisor_prepare_path(target, &prepared) == SPISOR_OK);
    spisor_remove_prepared_file(&prepared);
    spisor_release_prepared_path(&prepared);
    char *replacement = spisor_temporary_path_for(target);
    FILE *file = replacement == NULL ? NULL : spisor_windows_create_new(replacement, &out_of_memory);
    CHECK(file != NULL && fputs(CONTENT, file) >= 0);
    if (file != NULL) {
        fclose(file);
    }
    return replacement;
}

static char *written_replacement(void) {
    return written_replacement_of(REPLACED);
}

static DWORD WINAPI finish_the_replacing_after_a_moment(LPVOID target) {
    int out_of_memory;
    char *replacement = written_replacement_of(target);
    SetEvent(replacing_halted);
    Sleep(200);
    int moved = spisor_windows_move_over(replacement, target, &out_of_memory);
    spisor_memory_release(replacement);
    return (DWORD)moved;
}

/**
 * Halts a replacing where Windows has taken the old file from the name and not yet given it the new one, and ends it a
 * moment later.
 */
static HANDLE halt_a_replacing_of(char *target) {
    replacing_halted = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE thread = CreateThread(NULL, 0, finish_the_replacing_after_a_moment, target, 0, NULL);
    CHECK(thread != NULL && WaitForSingleObject(replacing_halted, 5000) == WAIT_OBJECT_0);
    CloseHandle(replacing_halted);
    return thread;
}

static HANDLE halt_a_replacing(void) {
    static char target[] = REPLACED;
    return halt_a_replacing_of(target);
}

static void expect_replaced(HANDLE thread) {
    DWORD moved = 0;
    WaitForSingleObject(thread, 5000);
    CHECK(GetExitCodeThread(thread, &moved) && moved == 1);
    CloseHandle(thread);
}

static void a_file_being_replaced_is_not_missing(void) {
    HANDLE thread = halt_a_replacing();
    CHECK(spisor_probe_file(REPLACED) == SPISOR_FILE_PRESENT);
    expect_replaced(thread);
}

static void a_file_being_replaced_is_read(void) {
    HANDLE thread = halt_a_replacing();
    read_back_equals(REPLACED, CONTENT);
    expect_replaced(thread);
}

/** The search for a replacement needs the long form of a path sooner than the path itself does. */
static void a_file_being_replaced_is_not_missing_though_only_its_replacement_has_a_long_path(size_t length) {
    char target[300];
    int written = snprintf(target, sizeof target, "%s/", SPISOR_SCRATCH_PATH);
    CHECK(written > 0 && (size_t)written < length);
    memset(target + written, 'n', length - (size_t)written);
    target[length] = '\0';
    HANDLE thread = halt_a_replacing_of(target);
    CHECK(spisor_probe_file(target) == SPISOR_FILE_PRESENT);
    expect_replaced(thread);
}

static void a_file_beside_one_of_another_name_is_missing_at_once(const char *suffix) {
    char other[1024];
    snprintf(other, sizeof other, "%s%s", REPLACED, suffix);
    remove(REPLACED);
    CHECK(write_fixture(other, CONTENT));
    ULONGLONG since = GetTickCount64();
    CHECK(spisor_probe_file(REPLACED) == SPISOR_FILE_MISSING);
    CHECK(GetTickCount64() - since < 500);
    remove(other);
}

static void age(const char *path, long long seconds) {
    FILETIME written;
    ULARGE_INTEGER time;
    GetSystemTimeAsFileTime(&written);
    time.LowPart = written.dwLowDateTime;
    time.HighPart = written.dwHighDateTime;
    time.QuadPart -= (ULONGLONG)(seconds * 10000000LL);
    written.dwLowDateTime = time.LowPart;
    written.dwHighDateTime = time.HighPart;
    HANDLE file = CreateFileA(path, FILE_WRITE_ATTRIBUTES, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(file != INVALID_HANDLE_VALUE && SetFileTime(file, NULL, NULL, &written));
    CloseHandle(file);
}

/** A replacement whose writer died says nothing about the file, nor does one from a time still to come. */
static void a_file_beside_a_replacement_left_behind_is_missing_at_once(long long seconds) {
    char *replacement = written_replacement();
    age(replacement, seconds);
    ULONGLONG since = GetTickCount64();
    CHECK(spisor_probe_file(REPLACED) == SPISOR_FILE_MISSING);
    CHECK(GetTickCount64() - since < 500);
    remove(replacement);
    spisor_memory_release(replacement);
}

static void a_replacing_that_never_ends_is_waited_out(void) {
    char *replacement = written_replacement();
    ULONGLONG since = GetTickCount64();
    CHECK(spisor_probe_file(REPLACED) == SPISOR_FILE_MISSING);
    CHECK(GetTickCount64() - since >= 900);
    remove(replacement);
    spisor_memory_release(replacement);
}

/** A dot segment under the extended-length prefix is taken literally, so the allocation-free form refuses one. */
static void reads_a_file_another_program_holds_alone_for_a_moment(void) {
    static const char *const path = SPISOR_SCRATCH_PATH "/held-for-a-moment.txt";
    CHECK(write_fixture(path, CONTENT));
    HANDLE held = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    HANDLE thread = CreateThread(NULL, 0, close_after_a_moment, held, 0, NULL);
    read_back_equals(path, CONTENT);
    CHECK(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
    CloseHandle(thread);
}

static void a_long_path_holding_a_dot_segment_is_refused(void) {
    char base[400];
    char kept[500];
    char inner[500];
    snprintf(base, sizeof base, "%s/%0250d", SPISOR_SCRATCH_PATH, 0);
    snprintf(kept, sizeof kept, "%s/kept.txt", base);
    snprintf(inner, sizeof inner, "%s/inner", base);
    CHECK(spisor_make_directories(inner) == SPISOR_OK);
    CHECK(spisor_replace_file(kept, (const uint8_t *)"kept", 4) == SPISOR_OK);
    const char *segments[2] = {"/inner/../kept.txt", "/./kept.txt"};
    for (size_t index = 0; index < 2; index++) {
        char path[600];
        wchar_t wide[1024];
        snprintf(path, sizeof path, "%s%s", base, segments[index]);
        CHECK(!spisor_wide_path_into(path, wide, sizeof wide / sizeof wide[0]));
        CHECK(!spisor_remove_file_in_place(path));
        CHECK(spisor_probe_file(kept) == SPISOR_FILE_PRESENT);
    }
    spisor_prepared_path removal = {NULL, NULL};
    CHECK(spisor_remove_file_in_place(kept));
    CHECK(spisor_prepare_path(inner, &removal) == SPISOR_OK && spisor_remove_prepared_directory(&removal));
    spisor_release_prepared_path(&removal);
    CHECK(spisor_prepare_path(base, &removal) == SPISOR_OK && spisor_remove_prepared_directory(&removal));
    spisor_release_prepared_path(&removal);
}
#endif

#if defined(_WIN32)
/** A temporary file is created only where nothing stands, so a second writer naming it is refused, never truncating. */
static void a_temporary_is_never_created_over_an_existing_file(void) {
    int out_of_memory = 0;
    const char *path = SPISOR_SCRATCH_PATH "/created-new.tmp";
    FILE *file;
    CHECK(write_fixture(path, "kept"));
    file = spisor_windows_create_new(path, &out_of_memory);
    CHECK(file == NULL && !out_of_memory);
    if (file != NULL) {
        fclose(file);
    }
    read_back_equals(path, "kept");
    remove(path);
}
#endif

#if !defined(_WIN32)
static void name_shared_log(char *path, size_t size, int index) {
    snprintf(path, size, SPISOR_SCRATCH_PATH "/shared.%d.log", index);
}

static int append_to_every_shared_log(void) {
    int refusals = 0;
    for (int index = 0; index < SHARED_LOGS; index++) {
        char path[1024];
        name_shared_log(path, sizeof path, index);
        refusals += spisor_append_file(path, (const uint8_t *)"x", 1) != SPISOR_OK;
    }
    return refusals;
}

static void writers_that_begin_one_log_at_once_all_append(void) {
    pid_t writers[WRITERS];
    char path[1024];
    for (int index = 0; index < SHARED_LOGS; index++) {
        name_shared_log(path, sizeof path, index);
        remove(path);
    }
    for (int index = 0; index < WRITERS; index++) {
        writers[index] = fork();
        if (writers[index] == 0) {
            _exit(append_to_every_shared_log() > 0);
        }
    }
    for (int index = 0; index < WRITERS; index++) {
        int status = -1;
        CHECK(waitpid(writers[index], &status, 0) == writers[index] && status == 0);
    }
    int complete = 0;
    for (int index = 0; index < SHARED_LOGS; index++) {
        struct stat log;
        name_shared_log(path, sizeof path, index);
        complete += stat(path, &log) == 0 && log.st_size == WRITERS;
    }
    CHECK(complete == SHARED_LOGS);
}
#endif

int main(void) {
    a_directory_exists();
    a_missing_file_does_not();
    a_directory_is_not_readable();
    a_non_ascii_name_round_trips();
    an_empty_file_reads_as_empty();
    make_directories_creates_nested();
    append_creates_then_appends();
    replace_overwrites_existing();
    replace_into_missing_directory_fails();
    replace_through_a_link_changes_the_target_and_keeps_the_link();
    replace_through_a_dangling_link_is_refused();
    a_private_replace_never_writes_through_a_link();
#if !defined(_WIN32)
    writers_that_begin_one_log_at_once_all_append();
    replace_keeps_the_permission_bits();
    private_replace_creates_and_keeps_an_owner_only_file();
    a_replacement_carries_its_final_mode_before_any_byte_is_written();
#endif
    private_replace_writes_the_bytes();
#if defined(_WIN32)
    replace_sets_a_running_image_aside_and_takes_its_place();
    sets_two_running_images_aside_in_turn_and_removes_both_once_they_exit();
    a_running_image_never_leaves_its_name_while_it_is_replaced();
    moves_the_newest_image_set_aside_back_only_when_none_stands();
    moves_a_program_nobody_may_write_in_onto_its_name();
    replaces_a_fresh_executable_held_for_a_moment_after_retrying();
    reads_a_file_another_program_holds_alone_for_a_moment();
    a_file_being_replaced_is_not_missing();
    a_file_being_replaced_is_read();
    a_file_being_replaced_is_not_missing_though_only_its_replacement_has_a_long_path(239);
    a_file_being_replaced_is_not_missing_though_only_its_replacement_has_a_long_path(240);
    a_file_being_replaced_is_not_missing_though_only_its_replacement_has_a_long_path(247);
    a_file_being_replaced_is_not_missing_though_only_its_replacement_has_a_long_path(248);
    a_file_beside_one_of_another_name_is_missing_at_once(".bak.tmp");
    a_file_beside_one_of_another_name_is_missing_at_once("..tmp");
    a_file_beside_one_of_another_name_is_missing_at_once(".notsixteenhexes1.tmp");
    a_file_beside_a_replacement_left_behind_is_missing_at_once(60);
    a_file_beside_a_replacement_left_behind_is_missing_at_once(-60);
    a_replacing_that_never_ends_is_waited_out();
    a_long_path_holding_a_dot_segment_is_refused();
    a_temporary_is_never_created_over_an_existing_file();
#endif
    return summary_with_links("file_test");
}
