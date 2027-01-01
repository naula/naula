#include <stdlib.h>
#include <string.h>

#include "disk.h"
#include "naula/memory.h"

static int compare_names(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

void disk_names_sort(char **names, size_t count) {
    if (count > 1) {
        qsort(names, count, sizeof *names, compare_names);
    }
}

void disk_names_release(char **names, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(names[index]);
    }
    naula_memory_release(names);
}
