#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "naula/home.h"
#include "naula/id.h"
#include "naula/json.h"
#include "naula/layout_apply.h"
#include "naula/metadata.h"
#include "naula/provider.h"
#include "naula/reconcile.h"
#include "naula/repo_file.h"
#include "naula/resolve.h"

#define GUARD_BYTES 64
#define GUARD 0xAB
#define FIRST_SHAPE(type, member) (offsetof(type, member) + sizeof ((type *)0)->member)

/**
 * One public entry point given a caller-sized struct: `call` receives a block whose leading `size` states `stated`
 * bytes and whose struct as this build knows it may be larger, followed by guard bytes.
 */
typedef struct shape_case {
    const char *name;
    size_t full;
    size_t stated;
    void (*call)(void *subject);
} shape_case;

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static void parse_id(void *subject) {
    naula_refusal refusal = fresh_refusal();
    naula_id *id = subject;
    if (naula_id_parse("git:4b825dc642cb6eb9a060e54bf8d69288fbee4904/kernel", 51, id, &refusal) == NAULA_OK) {
        naula_id_release(id);
    }
}

static void release_id(void *subject) {
    naula_id_release(subject);
}

static void parse_place(void *subject) {
    naula_refusal refusal = fresh_refusal();
    naula_place *place = subject;
    if (naula_place_parse("github:7", place, &refusal) == NAULA_OK) {
        naula_place_release(place);
    }
}

static void release_place(void *subject) {
    naula_place_release(subject);
}

static void release_home(void *subject) {
    naula_home_release(subject);
}

static void release_metadata(void *subject) {
    naula_metadata_release(subject);
}

static void release_repository(void *subject) {
    naula_repository_release(subject);
}

static void read_root_file(void *subject) {
    naula_refusal refusal = fresh_refusal();
    naula_root_file *file = subject;
    naula_status status = naula_root_file_read("shape-test-no-such-root", file, &refusal);
    if (status == NAULA_OK) {
        naula_root_file_release(file);
    }
}

static void release_root_file(void *subject) {
    naula_root_file_release(subject);
}

static void parse_repo_file(void *subject) {
    static const char text[] = "{\"format\":2,\"id\":\"git:4b825dc642cb6eb9a060e54bf8d69288fbee4904\"}";
    naula_refusal refusal = fresh_refusal();
    naula_repo_file *file = subject;
    naula_repo_file_parse((const uint8_t *)text, sizeof text - 1, file, &refusal);
    naula_repo_file_release(file);
}

static void reconcile(void *subject) {
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_reconcile(NULL, ".", NULL, subject, &refusal) == NAULA_REFUSED);
}

static void resolve(void *subject) {
    naula_refusal refusal = fresh_refusal();
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    CHECK(naula_resolve(NULL, &reference, NULL, subject, &refusal) == NAULA_REFUSED);
}

static void release_resolution(void *subject) {
    naula_resolution_release(subject);
}

/** Runs `call` on a block of `stated` zeroed bytes followed by guards, and counts the guards it changed. */
static void expect_within(const shape_case *test) {
    unsigned char *block = malloc(test->stated + GUARD_BYTES + test->full);
    CHECK(block != NULL);
    if (block == NULL) {
        return;
    }
    memset(block, 0, test->stated);
    memset(block + test->stated, GUARD, GUARD_BYTES + test->full);
    uint32_t size = (uint32_t)test->stated;
    memcpy(block, &size, sizeof size);
    test->call(block);
    size_t changed = 0;
    for (size_t index = test->stated; index < test->stated + GUARD_BYTES + test->full; index++) {
        changed += block[index] != GUARD;
    }
    if (changed != 0) {
        fprintf(stderr, "%s: %zu bytes written past the %zu its caller stated (the struct is %zu)\n", test->name, changed,
                test->stated, test->full);
        check_failures++;
    }
    free(block);
}

int main(void) {
    naula_json_use_allocator();
    const shape_case cases[] = {
        {"naula_id_parse", sizeof(naula_id), FIRST_SHAPE(naula_id, segment_count), parse_id},
        {"naula_id_parse below its first shape", sizeof(naula_id), FIRST_SHAPE(naula_id, segment_count) - 1, parse_id},
        {"naula_id_release", sizeof(naula_id), FIRST_SHAPE(naula_id, segment_count), release_id},
        {"naula_place_parse", sizeof(naula_place), FIRST_SHAPE(naula_place, url), parse_place},
        {"naula_place_parse below its first shape", sizeof(naula_place), FIRST_SHAPE(naula_place, url) - 1,
         parse_place},
        {"naula_place_release", sizeof(naula_place), FIRST_SHAPE(naula_place, url), release_place},
        {"naula_home_release", sizeof(naula_home), FIRST_SHAPE(naula_home, url), release_home},
        {"naula_metadata_release", sizeof(naula_metadata), FIRST_SHAPE(naula_metadata, present), release_metadata},
        {"naula_repository_release", sizeof(naula_repository), FIRST_SHAPE(naula_repository, etag),
         release_repository},
        {"naula_root_file_read", sizeof(naula_root_file), FIRST_SHAPE(naula_root_file, extra_count), read_root_file},
        {"naula_root_file_read below its first shape", sizeof(naula_root_file),
         FIRST_SHAPE(naula_root_file, extra_count) - 1, read_root_file},
        {"naula_root_file_release", sizeof(naula_root_file), FIRST_SHAPE(naula_root_file, extra_count),
         release_root_file},
        {"naula_repo_file_parse", sizeof(naula_repo_file), FIRST_SHAPE(naula_repo_file, member_of), parse_repo_file},
        {"naula_reconcile below its first shape", sizeof(naula_reconcile_report), sizeof(uint32_t), reconcile},
        {"naula_resolve below its first shape", sizeof(naula_resolution), sizeof(uint32_t), resolve},
        {"naula_resolution_release", sizeof(naula_resolution), FIRST_SHAPE(naula_resolution, cache_problem),
         release_resolution},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        expect_within(&cases[index]);
    }
    return check_summary("shape_test");
}
