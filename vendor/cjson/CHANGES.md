# Changes to the vendored cJSON

`cJSON.c`, `cJSON.h` and `LICENSE` are cJSON 1.7.19 (https://github.com/DaveGamble/cJSON, commit
c859b25da02955fef659d658b8f324b5cde87be3) with `naula.patch` applied.

## No global error place

cJSON notes where the last parse failed in one global and answers it from `cJSON_GetErrorPtr`. Every parse writes it, so
two threads that parse at once race. naula parses in several threads and so do programs built on it, and nobody read the
answer: the global and the function are gone. Whoever needs the place asks `cJSON_ParseWithLengthOpts` for
`return_parse_end`, which tells it of that parse alone.

cJSON's development branch still had the global on 2026-12-25.

## Taking a newer cJSON

1. Put the new `cJSON.c`, `cJSON.h` and `LICENSE` here unchanged.
2. `git apply vendor/cjson/naula.patch`. Drop a change cJSON has made itself.
3. Write the patch again from the difference, and the version and commit above.

A build with naula's tests refuses a cJSON without the change.
