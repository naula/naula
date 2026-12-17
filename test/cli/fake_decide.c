#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** Stands in for naula-decide, misbehaving in the way the name it was copied to says. */

static int write_answers(const unsigned char *bytes, size_t length) {
    FILE *file = fopen("answers", "wb");
    if (file == NULL) {
        return 9;
    }
    int written = fwrite(bytes, 1, length, file) == length;
    return fclose(file) == 0 && written ? 0 : 9;
}

/** A whole verdict of `version` that answered no repo: five numbers of eight bytes, with an empty message's NUL. */
static int answer_nobody(unsigned char version) {
    unsigned char bytes[41];
    memset(bytes, 0, sizeof bytes);
    bytes[0] = version;
    return write_answers(bytes, sizeof bytes);
}

int main(int count, char **values) {
    const char *name = count > 0 ? values[0] : "";
    if (strstr(name, "answers-garbage") != NULL) {
        return write_answers((const unsigned char *)"\1\0\0\0\0\0\0\0return 1", 16);
    }
    if (strstr(name, "answers-another-version") != NULL) {
        return answer_nobody(99);
    }
    if (strstr(name, "answers-nobody") != NULL) {
        return answer_nobody(1);
    }
    if (strstr(name, "knows-another-version") != NULL) {
        return 3;
    }
    if (strstr(name, "tells-its-environment") != NULL) {
        const char *secret = getenv("NAULA_TEST_SECRET");
        const char *path = getenv("PATH");
        fprintf(stderr, "secret %s, path %s\033[2J", secret == NULL ? "unset" : secret, path == NULL ? "unset" : "set");
        return 7;
    }
    return 0;
}
