#include <stdio.h>
#include <stdlib.h>

#include <windows.h>

/** Stands in for git: writes the error mode it was started with, and is too old for naula to go on. */
int main(void) {
    const char *path = getenv("NAULA_TEST_MODE_FILE");
    FILE *file = path == NULL ? NULL : fopen(path, "wb");
    if (file == NULL) {
        return 1;
    }
    fprintf(file, "%u", GetErrorMode());
    fclose(file);
    fputs("git version 2.19.0\n", stdout);
    return 0;
}
