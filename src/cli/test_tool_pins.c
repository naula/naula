#include "test_tool_pins.h"

#include <stdio.h>
#include <stdlib.h>

#define PIN_LIMIT 8

typedef struct pin_words {
    char tool[32];
    char version[64];
    char system[32];
    char sha256[65];
    char folder[128];
    char url[256];
} pin_words;

static pin_words words[PIN_LIMIT];
static ci_tool_pin pins[PIN_LIMIT];

static int read_pin(FILE *file, pin_words *into, ci_tool_pin *pin) {
    *pin = (ci_tool_pin){into->tool, into->version, into->system, into->sha256, into->folder, into->url};
    return fscanf(file, "%31s %63s %31s %64s %127s %255s", into->tool, into->version, into->system, into->sha256,
                  into->folder, into->url) == 6;
}

size_t cli_test_tool_pin_count(void) {
    const char *path = getenv("NAULA_TEST_TOOL_PINS");
    FILE *file = path == NULL ? NULL : fopen(path, "r");
    size_t count = 0;
    while (file != NULL && count < PIN_LIMIT && read_pin(file, &words[count], &pins[count])) {
        count++;
    }
    if (file != NULL) {
        fclose(file);
    }
    return count;
}

const ci_tool_pin *cli_test_tool_pin_at(size_t index) {
    return &pins[index];
}
