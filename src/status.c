#include "naula/status.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void copy_truncated(char *destination, size_t capacity, const char *text) {
    size_t length = text == NULL ? 0 : strlen(text);
    if (length >= capacity) {
        length = capacity - 1;
    }
    if (length > 0) {
        memcpy(destination, text, length);
    }
    destination[length] = '\0';
}

static void fill_refusal(naula_refusal *refusal, const char *code, const char *fix, const char *format, va_list arguments) {
    refusal->size = (uint32_t)sizeof *refusal;
    copy_truncated(refusal->code, sizeof refusal->code, code);
    refusal->fix = fix;
    vsnprintf(refusal->detail, sizeof refusal->detail, format, arguments);
    refusal->detail[sizeof refusal->detail - 1] = '\0';
}

void naula_refuse(naula_refusal *refusal, const char *code, const char *fix, const char *format, ...) {
    va_list arguments;
    if (refusal == NULL) {
        return;
    }
    va_start(arguments, format);
    fill_refusal(refusal, code, fix, format, arguments);
    va_end(arguments);
}

void naula_refuse_on_one_line(naula_refusal *refusal, const char *code, const char *fix, const char *format, ...) {
    va_list arguments;
    if (refusal == NULL) {
        return;
    }
    va_start(arguments, format);
    fill_refusal(refusal, code, fix, format, arguments);
    va_end(arguments);
    for (char *at = refusal->detail; *at != '\0'; at++) {
        unsigned char character = (unsigned char)*at;
        *at = character < 0x20 || character == 0x7F ? '?' : *at;
    }
}

/** Volatile, so no compiler can know that it is memset and leave out what fills a block about to be released. */
static void *(*const volatile fill)(void *, int, size_t) = memset;

void naula_overwrite(void *bytes, size_t length) {
    if (length > 0) {
        fill(bytes, 0, length);
    }
}
