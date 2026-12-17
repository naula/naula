#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "check.h"
#include "naula/run.h"

/**
 * With error mode 0, as a CI runner starts its programs, Windows shows a dialog for a missing DLL and waits for somebody to
 * close it, in the program that misses it. So what naula starts must inherit a mode that lets none open.
 */
static void expect_no_dialogs(const char *const *arguments, const char *const *environment) {
    const UINT wanted = SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX;
    naula_run_result result;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    remove(NAULA_MODE_FILE);
    if (naula_run(arguments, NULL, environment, &result, &refusal) != NAULA_OK) {
        check_text(refusal.detail, "a run", arguments[0]);
        return;
    }
    naula_run_result_release(&result);
    char mode[32] = "";
    FILE *file = fopen(NAULA_MODE_FILE, "rb");
    if (file != NULL) {
        mode[fread(mode, 1, sizeof mode - 1, file)] = '\0';
        fclose(file);
    }
    if (mode[0] == '\0' || (strtoul(mode, NULL, 10) & wanted) != wanted) {
        fprintf(stderr, "%s started git with error mode \"%s\"\n", arguments[0], mode);
        check_failures++;
    }
}

int main(void) {
    const char *command[] = {NAULA_COMMAND, "check", NULL};
    const char *helper[] = {NAULA_HELPER, "origin", "naula::git:0123456789012345678901234567890123456789", NULL};
    const char *environment[] = {"PATH=" NAULA_FAKE_GIT_FOLDER, "NAULA_TEST_MODE_FILE=" NAULA_MODE_FILE, NULL};
    SetErrorMode(0);
    expect_no_dialogs(command, environment);
    expect_no_dialogs(helper, environment);
    return check_summary("error_mode_test");
}
