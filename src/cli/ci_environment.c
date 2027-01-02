#include "ci_environment.h"

#include <string.h>

#include "ci_command.h"
#include "cli.h"
#include "naula/memory.h"

#define REMOVE_EVERY_VARIABLE "*"

static const char *const KEPT[] = {
    "PATH", "HOME", "LANG", "LANGUAGE", "LC_ALL", "LC_CTYPE", "TZ",
#if defined(_WIN32)
    "SystemRoot", "SystemDrive", "windir", "ComSpec", "PATHEXT", "OS", "TEMP", "TMP", "USERPROFILE", "HOMEDRIVE",
    "HOMEPATH", "APPDATA", "LOCALAPPDATA", "ALLUSERSPROFILE", "PUBLIC", "ProgramData", "ProgramFiles",
    "ProgramFiles(x86)", "ProgramW6432", "CommonProgramFiles", "CommonProgramFiles(x86)", "CommonProgramW6432",
    "NUMBER_OF_PROCESSORS", "PROCESSOR_ARCHITECTURE", "PROCESSOR_ARCHITEW6432",
    /* Where a machine with many modules keeps what PowerShell knows of them, which each start else finds out anew. */
    "PSModuleAnalysisCachePath",
#else
    "TMPDIR",
#endif
};
#define KEPT_COUNT (sizeof KEPT / sizeof KEPT[0])

static int is_added(const ci_texts *additions, const char *name) {
    for (size_t index = 0; index < additions->count; index++) {
        if (ci_variable_is(additions->items[index], name)) {
            return 1;
        }
    }
    return 0;
}

/** Whether one of `additions` sets the variable `entry`, as `NAME=value`, sets. */
static int is_replaced(const ci_texts *additions, char *entry) {
    char *equals = strchr(entry, '=');
    *equals = '\0';
    int replaced = is_added(additions, entry);
    *equals = '=';
    return replaced;
}

static naula_status add(ci_texts *environment, char *entry) {
    environment->items[environment->count] = entry;
    environment->count += entry != NULL;
    return entry == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status keep(ci_texts *environment, const char *name) {
    char *value = cli_environment(name);
    naula_status status = value == NULL ? NAULA_OK : add(environment, cli_format("%s=%s", name, value));
    naula_memory_release(value);
    return status;
}

naula_status ci_environment_build(const ci_texts *placed, const ci_texts *additions, ci_texts *environment) {
    size_t capacity = placed->count + additions->count + KEPT_COUNT + 3;
    environment->count = 0;
    environment->items = naula_memory_allocate(capacity * sizeof *environment->items);
    if (environment->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(environment->items, 0, capacity * sizeof *environment->items);
    naula_status status = add(environment, naula_memory_duplicate_text(REMOVE_EVERY_VARIABLE));
    for (size_t index = 0; status == NAULA_OK && index < KEPT_COUNT; index++) {
        status = is_added(placed, KEPT[index]) || is_added(additions, KEPT[index]) ? NAULA_OK : keep(environment, KEPT[index]);
    }
    if (status == NAULA_OK && !is_added(additions, "CI")) {
        status = add(environment, naula_memory_duplicate_text("CI=true"));
    }
    for (size_t index = 0; status == NAULA_OK && index < placed->count; index++) {
        if (!is_replaced(additions, placed->items[index])) {
            status = add(environment, naula_memory_duplicate_text(placed->items[index]));
        }
    }
    for (size_t index = 0; status == NAULA_OK && index < additions->count; index++) {
        status = add(environment, naula_memory_duplicate_text(additions->items[index]));
    }
    return status;
}
