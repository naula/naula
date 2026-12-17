#include "decide/decide_exchange.h"

#include <string.h>

#include "naula/memory.h"

#define NUMBER_BYTES 8u

typedef struct byte_writer {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
    int is_out_of_memory;
} byte_writer;

static void put_bytes(byte_writer *writer, const void *bytes, size_t length) {
    if (writer->is_out_of_memory) {
        return;
    }
    if (length > writer->capacity - writer->length) {
        size_t capacity = writer->capacity == 0 ? 4096 : writer->capacity;
        while (length > capacity - writer->length) {
            capacity *= 2;
        }
        uint8_t *grown = naula_memory_reallocate(writer->bytes, capacity);
        if (grown == NULL) {
            writer->is_out_of_memory = 1;
            return;
        }
        writer->bytes = grown;
        writer->capacity = capacity;
    }
    if (length > 0) {
        memcpy(writer->bytes + writer->length, bytes, length);
        writer->length += length;
    }
}

static void put_number(byte_writer *writer, uint64_t number) {
    uint8_t bytes[NUMBER_BYTES];
    for (size_t index = 0; index < NUMBER_BYTES; index++) {
        bytes[index] = (uint8_t)(number >> (8 * index));
    }
    put_bytes(writer, bytes, sizeof bytes);
}

/** A NUL follows the bytes, outside their length, so the reader hands a text out where it lies. */
static void put_text(byte_writer *writer, const void *text, size_t length) {
    put_number(writer, length);
    put_bytes(writer, text, length);
    put_bytes(writer, "", 1);
}

static void put_string(byte_writer *writer, const char *text) {
    put_text(writer, text, strlen(text));
}

static void put_version(byte_writer *writer) {
    put_number(writer, DECIDE_EXCHANGE_VERSION);
    put_string(writer, NAULA_DECIDE_VERSION);
}

static naula_status finish(byte_writer *writer, uint8_t **bytes, size_t *length) {
    if (writer->is_out_of_memory) {
        naula_memory_release(writer->bytes);
        return NAULA_OUT_OF_MEMORY;
    }
    *bytes = writer->bytes;
    *length = writer->length;
    return NAULA_OK;
}

static void put_fact(byte_writer *writer, const decide_fact *fact) {
    put_string(writer, fact->name);
    put_number(writer, (uint64_t)fact->kind);
    if (fact->kind == DECIDE_FACT_TEXT) {
        put_string(writer, fact->text);
    } else if (fact->kind == DECIDE_FACT_LIST) {
        put_number(writer, fact->list_count);
        for (size_t index = 0; index < fact->list_count; index++) {
            put_string(writer, fact->list[index]);
        }
    } else if (fact->kind == DECIDE_FACT_NUMBER) {
        put_number(writer, (uint64_t)fact->number);
    } else if (fact->kind == DECIDE_FACT_FLAG) {
        put_number(writer, fact->flag != 0);
    }
}

naula_status decide_question_write(const decide_question *question, uint8_t **bytes, size_t *length) {
    byte_writer writer = {NULL, 0, 0, 0};
    put_version(&writer);
    put_string(&writer, question->script_name);
    put_text(&writer, question->script, question->script_length);
    put_string(&writer, question->settings);
    put_number(&writer, question->subject_count);
    for (size_t index = 0; index < question->subject_count; index++) {
        const decide_subject *subject = &question->subjects[index];
        put_string(&writer, subject->label);
        put_number(&writer, subject->fact_count);
        for (size_t fact = 0; fact < subject->fact_count; fact++) {
            put_fact(&writer, &subject->facts[fact]);
        }
    }
    return finish(&writer, bytes, length);
}

naula_status decide_verdict_write(const decide_verdict *verdict, uint8_t **bytes, size_t *length) {
    byte_writer writer = {NULL, 0, 0, 0};
    put_version(&writer);
    put_number(&writer, (uint64_t)verdict->failure);
    put_number(&writer, verdict->subject == DECIDE_NO_SUBJECT ? UINT64_MAX : verdict->subject);
    put_string(&writer, verdict->message == NULL ? "" : verdict->message);
    put_number(&writer, verdict->answer_count);
    for (size_t index = 0; index < verdict->answer_count; index++) {
        const decide_answer *answer = &verdict->answers[index];
        put_number(&writer, (uint64_t)answer->kind);
        if (answer->kind == DECIDE_TEXT) {
            put_string(&writer, answer->text);
        }
    }
    return finish(&writer, bytes, length);
}

/** A reader that failed once answers zeros and empty texts from then on, so its caller asks `status` at the end. */
typedef struct byte_reader {
    const uint8_t *at;
    size_t left;
    naula_status status;
} byte_reader;

static void fail(byte_reader *reader, naula_status status) {
    if (reader->status == NAULA_OK) {
        reader->status = status;
    }
    reader->left = 0;
}

static uint64_t take_number(byte_reader *reader) {
    if (reader->left < NUMBER_BYTES) {
        fail(reader, NAULA_MALFORMED);
        return 0;
    }
    uint64_t number = 0;
    for (size_t index = 0; index < NUMBER_BYTES; index++) {
        number |= (uint64_t)reader->at[index] << (8 * index);
    }
    reader->at += NUMBER_BYTES;
    reader->left -= NUMBER_BYTES;
    return number;
}

static const uint8_t *take_bytes(byte_reader *reader, size_t *length) {
    uint64_t stated = take_number(reader);
    if (stated >= reader->left || reader->at[stated] != '\0') {
        fail(reader, NAULA_MALFORMED);
        *length = 0;
        return (const uint8_t *)"";
    }
    const uint8_t *bytes = reader->at;
    *length = (size_t)stated;
    reader->at += *length + 1;
    reader->left -= *length + 1;
    return bytes;
}

static const char *take_string(byte_reader *reader) {
    size_t length = 0;
    const char *text = (const char *)take_bytes(reader, &length);
    if (strlen(text) != length) {
        fail(reader, NAULA_MALFORMED);
        return "";
    }
    return text;
}

/**
 * How many items follow, with a zeroed block for them in `items`: none where the bytes left could not hold that many, so a
 * broken count never asks for memory.
 */
static size_t take_items(byte_reader *reader, size_t item_size, void **items) {
    uint64_t stated = take_number(reader);
    *items = NULL;
    if (stated > reader->left / NUMBER_BYTES) {
        fail(reader, NAULA_MALFORMED);
        return 0;
    }
    if (stated == 0) {
        return 0;
    }
    *items = naula_memory_allocate((size_t)stated * item_size);
    if (*items == NULL) {
        fail(reader, NAULA_OUT_OF_MEMORY);
        return 0;
    }
    memset(*items, 0, (size_t)stated * item_size);
    return (size_t)stated;
}

static void take_version(byte_reader *reader) {
    if (take_number(reader) != DECIDE_EXCHANGE_VERSION ||
        (reader->status == NAULA_OK && strcmp(take_string(reader), NAULA_DECIDE_VERSION) != 0)) {
        fail(reader, NAULA_REFUSED);
    }
}

static naula_status finish_reading(byte_reader *reader) {
    if (reader->left != 0) {
        fail(reader, NAULA_MALFORMED);
    }
    return reader->status;
}

static void take_list(byte_reader *reader, decide_fact *fact) {
    void *items = NULL;
    size_t count = take_items(reader, sizeof(char *), &items);
    char **list = items;
    for (size_t index = 0; index < count; index++) {
        list[index] = (char *)take_string(reader);
    }
    fact->list = list;
    fact->list_count = count;
}

static void take_fact(byte_reader *reader, decide_fact *fact) {
    fact->name = take_string(reader);
    uint64_t kind = take_number(reader);
    if (kind < DECIDE_FACT_TEXT || kind > DECIDE_FACT_UNREAD) {
        fail(reader, NAULA_MALFORMED);
        return;
    }
    fact->kind = (decide_kind)kind;
    if (fact->kind == DECIDE_FACT_TEXT) {
        fact->text = take_string(reader);
    } else if (fact->kind == DECIDE_FACT_LIST) {
        take_list(reader, fact);
    } else if (fact->kind == DECIDE_FACT_NUMBER) {
        fact->number = (int64_t)take_number(reader);
    } else if (fact->kind == DECIDE_FACT_FLAG) {
        fact->flag = take_number(reader) != 0;
    }
}

static void take_subject(byte_reader *reader, decide_subject *subject) {
    subject->label = take_string(reader);
    void *items = NULL;
    size_t count = take_items(reader, sizeof(decide_fact), &items);
    decide_fact *facts = items;
    subject->facts = facts;
    subject->fact_count = count;
    for (size_t index = 0; index < count; index++) {
        take_fact(reader, &facts[index]);
    }
}

naula_status decide_question_read(const uint8_t *bytes, size_t length, decide_question *question) {
    byte_reader reader = {bytes, length, NAULA_OK};
    memset(question, 0, sizeof *question);
    take_version(&reader);
    question->script_name = take_string(&reader);
    question->script = take_bytes(&reader, &question->script_length);
    question->settings = take_string(&reader);
    void *items = NULL;
    size_t count = take_items(&reader, sizeof(decide_subject), &items);
    decide_subject *subjects = items;
    question->subjects = subjects;
    question->subject_count = count;
    for (size_t index = 0; index < count; index++) {
        take_subject(&reader, &subjects[index]);
    }
    naula_status status = finish_reading(&reader);
    if (status != NAULA_OK) {
        decide_question_release(question);
    }
    return status;
}

void decide_question_release(decide_question *question) {
    for (size_t index = 0; index < question->subject_count; index++) {
        const decide_subject *subject = &question->subjects[index];
        for (size_t fact = 0; fact < subject->fact_count; fact++) {
            naula_memory_release((void *)subject->facts[fact].list);
        }
        naula_memory_release((void *)subject->facts);
    }
    naula_memory_release((void *)question->subjects);
    memset(question, 0, sizeof *question);
}

static char *take_copy(byte_reader *reader, size_t limit) {
    const char *text = take_string(reader);
    if (strlen(text) > limit) {
        fail(reader, NAULA_MALFORMED);
        return NULL;
    }
    char *copy = naula_memory_duplicate_text(text);
    if (copy == NULL) {
        fail(reader, NAULA_OUT_OF_MEMORY);
    }
    return copy;
}

static void take_answer(byte_reader *reader, decide_answer *answer) {
    uint64_t kind = take_number(reader);
    if (kind > DECIDE_NO) {
        fail(reader, NAULA_MALFORMED);
        return;
    }
    answer->kind = (decide_answer_kind)kind;
    if (answer->kind == DECIDE_TEXT) {
        answer->text = take_copy(reader, DECIDE_ANSWER_LIMIT);
    }
}

naula_status decide_verdict_read(const uint8_t *bytes, size_t length, decide_verdict *verdict) {
    byte_reader reader = {bytes, length, NAULA_OK};
    memset(verdict, 0, sizeof *verdict);
    take_version(&reader);
    uint64_t failure = take_number(&reader);
    if (failure > DECIDE_ANSWER_INVALID) {
        fail(&reader, NAULA_MALFORMED);
    }
    uint64_t subject = take_number(&reader);
    verdict->message = take_copy(&reader, DECIDE_ANSWER_LIMIT);
    void *items = NULL;
    size_t count = take_items(&reader, sizeof(decide_answer), &items);
    verdict->failure = reader.status == NAULA_OK ? (decide_failure)failure : DECIDE_SCRIPT_FAILED;
    verdict->subject = subject >= SIZE_MAX ? DECIDE_NO_SUBJECT : (size_t)subject;
    verdict->answers = items;
    verdict->answer_count = count;
    for (size_t index = 0; index < count; index++) {
        take_answer(&reader, &verdict->answers[index]);
    }
    naula_status status = finish_reading(&reader);
    if (status != NAULA_OK) {
        decide_verdict_release(verdict);
    }
    return status;
}

void decide_answers_release(decide_answer *answers, size_t count) {
    for (size_t index = 0; answers != NULL && index < count; index++) {
        naula_memory_release(answers[index].text);
    }
    naula_memory_release(answers);
}

void decide_verdict_release(decide_verdict *verdict) {
    decide_answers_release(verdict->answers, verdict->answer_count);
    naula_memory_release(verdict->message);
    memset(verdict, 0, sizeof *verdict);
}
