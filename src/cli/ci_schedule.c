#include "ci_schedule.h"

#include <stddef.h>

typedef struct field_range {
    unsigned least;
    unsigned most;
} field_range;

static const field_range fields[] = {{0, 59}, {0, 23}, {1, 31}, {1, 12}, {0, 6}};
#define FIELD_COUNT (sizeof fields / sizeof fields[0])

static int is_digit(char character) {
    return character >= '0' && character <= '9';
}

/** Reads a number of one or two digits at `*at` and passes it, 0 where none stands there. */
static int read_number(const char **at, unsigned *number) {
    size_t digits = 0;
    *number = 0;
    for (; digits < 2 && is_digit(**at); digits++, (*at)++) {
        *number = *number * 10 + (unsigned)(**at - '0');
    }
    return digits > 0;
}

static int read_step(const char **at, const field_range *range) {
    unsigned step = 0;
    (*at)++;
    return read_number(at, &step) && step >= 1 && step <= range->most;
}

/** `*`, a number or a range, the first and the last with an optional step. */
static int read_item(const char **at, const field_range *range) {
    unsigned first = 0;
    unsigned last = 0;
    if (**at == '*') {
        (*at)++;
        return **at != '/' || read_step(at, range);
    }
    if (!read_number(at, &first) || first < range->least || first > range->most) {
        return 0;
    }
    if (**at != '-') {
        return 1;
    }
    (*at)++;
    return read_number(at, &last) && last >= first && last <= range->most && (**at != '/' || read_step(at, range));
}

static int read_field(const char **at, const field_range *range) {
    while (read_item(at, range)) {
        if (**at != ',') {
            return 1;
        }
        (*at)++;
    }
    return 0;
}

int ci_schedule_is_valid(const char *text) {
    for (size_t index = 0; index < FIELD_COUNT; index++) {
        char end = index + 1 < FIELD_COUNT ? ' ' : '\0';
        if (!read_field(&text, &fields[index]) || *text != end) {
            return 0;
        }
        text++;
    }
    return 1;
}
