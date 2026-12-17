#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "program_folder.h"

/** Prints the folder it finds itself in, for a test that starts it from many places. */
int main(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    char *folder = NULL;
    if (cli_program_folder(&folder, &refusal) != NAULA_OK) {
        fprintf(stderr, "%s: %s\n", refusal.code, refusal.detail);
        return 1;
    }
    fputs(folder, stdout);
    naula_memory_release(folder);
    return 0;
}
