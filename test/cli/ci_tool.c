#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** What a job of a test runs: `say <text>`, `write <path> <text>`, `remove <path>` or `fail <exit code>`. */
int main(int count, char **values) {
    if (count == 3 && strcmp(values[1], "say") == 0) {
        return printf("%s\n", values[2]) < 0;
    }
    if (count == 4 && strcmp(values[1], "write") == 0) {
        FILE *file = fopen(values[2], "wb");
        return file == NULL || fputs(values[3], file) < 0 || fclose(file) != 0;
    }
    if (count == 3 && strcmp(values[1], "remove") == 0) {
        return remove(values[2]) != 0;
    }
    return count == 3 && strcmp(values[1], "fail") == 0 ? atoi(values[2]) : 99;
}
