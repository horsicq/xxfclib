/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT */
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
/* Allocations of the header and of the WARC reader can be made to fail: the
 * fail_at-th one and the fail_too-th one (0: none), and with fail_on every
 * one after fail_at too. */
static size_t alloc_calls, fail_at, fail_too;
static bool fail_on;
static bool refuse(void)
{
    ++alloc_calls;
    return alloc_calls == fail_at || alloc_calls == fail_too || (fail_on && fail_at && alloc_calls > fail_at);
}
static void *test_alloc(size_t n) { return refuse() ? NULL : xx_mem_alloc(n); }
static void *test_calloc(size_t c, size_t n) { return refuse() ? NULL : xx_mem_calloc(c, n); }
static wchar_t *test_wide(const char *s) { return refuse() ? NULL : xx_str_utf8_to_unicode(s); }
static char *test_dup(const char *s) { return refuse() ? NULL : xx_str_dup(s); }
static char *test_concat(const char *a, const char *b) { return refuse() ? NULL : xx_str_concat(a, b); }
#define xx_mem_alloc test_alloc
#define xx_mem_calloc test_calloc
#define xx_str_utf8_to_unicode test_wide
#define xx_str_dup test_dup
#define xx_str_concat test_concat
#include "../src/formats/xx_archive_output_name.h"
#include "../src/formats/archive/warc/xx_warc.c"
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "names line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static void mapped(const char *raw, unsigned cp, unsigned flags, const char *want)
{
    char *name = xx_archive_output_name(raw, cp, flags);
    CHECK(name && !strcmp(name, want)); xx_mem_free(name);
}
static void refused(const char *raw, unsigned flags)
{
    char *name = xx_archive_output_name(raw, 1252, flags); CHECK(!name);
}
static size_t add_record_cap(char *buffer, size_t capacity, size_t at, const char *type, const char *uri, const char *payload, unsigned id)
{
    int n = snprintf(buffer + at, capacity - at,
        "WARC/1.0\r\nWARC-Type: %s\r\nWARC-Date: 2026-10-20T00:00:00Z\r\n"
        "WARC-Record-ID: <urn:test:%u>\r\nWARC-Target-URI: <%s>\r\nContent-Length: %u\r\n\r\n%s\r\n\r\n",
        type, id, uri, (unsigned)strlen(payload), payload);
    CHECK(n > 0 && (size_t)n < capacity - at); return at + (size_t)n;
}
static size_t add_record(char *buffer, size_t at, const char *type, const char *uri, const char *payload, unsigned id)
{
    return add_record_cap(buffer, 16000, at, type, uri, payload, id);
}

/* More members than the old 2048-member shortcut: only the members whose
 * output path clashes are suffixed, as the per-member scan decides. */
typedef struct { const char *name; } named_entry;
#define LARGE_SET 2104
static named_entry large_entries[LARGE_SET];
static void large_set(void)
{
    static char store[2100][40];
    xx_archive_output_index index;
    size_t i;
    for (i = 0; i < 2100; ++i) {
        snprintf(store[i], sizeof(store[i]), "dir%u\\file%u.txt", (unsigned)(i % 30U), (unsigned)i);
        large_entries[i].name = store[i];
    }
    large_entries[2100].name = "dir5";           /* a file named like a folder others are in */
    large_entries[2101].name = "same.txt";
    large_entries[2102].name = "same.txt";       /* a duplicate */
    large_entries[2103].name = "DIR6/FILE6.TXT"; /* the case variant of member 6 */
    xx_mem_zero(&index, sizeof(index));
    for (i = 0; i < LARGE_SET; ++i) {
        char *got = xx_archive_output_name(large_entries[i].name, 0, 0), *plain = xx_str_dup(got);
        bool want;
        int clash;
        CHECK(got && plain);
#if XX_ARCHIVE_OUTPUT_WIDE
        want = i == 6 || i >= 2100;
#else
        want = i >= 2100 && i < 2103; /* names that differ in case are distinct here */
#endif
        if (i % 97U == 0 || want) {
            XX_ARCHIVE_OUTPUT_SCAN(clash, plain, large_entries, LARGE_SET, i, name, 0, 0);
            CHECK(clash == (want ? 1 : 0)); /* the old exact rule agrees */
        }
        XX_ARCHIVE_OUTPUT_RESOLVE(got, &index, large_entries, LARGE_SET, i, name, 0, 0, NULL);
        CHECK(got && index.state == XX_ARCHIVE_OUTPUT_INDEX_READY);
        if (want) CHECK(!strncmp(got, plain, strlen(plain)) && strstr(got + strlen(plain), "~xx-") == got + strlen(plain));
        else CHECK(!strcmp(got, plain));
        xx_mem_free(got);
        xx_mem_free(plain);
    }
    /* No index (no memory): above the scan limit the member fails instead of being renamed. */
    {
        char *got = xx_archive_output_name(large_entries[10].name, 0, 0);
        xx_archive_output_index_fail(&index);
        CHECK(!index.keys && !index.order);
        XX_ARCHIVE_OUTPUT_RESOLVE(got, &index, large_entries, LARGE_SET, 10, name, 0, 0, NULL);
        CHECK(!got && index.state == XX_ARCHIVE_OUTPUT_INDEX_FAILED);
    }
    xx_archive_output_index_free(&index);
    CHECK(index.state == XX_ARCHIVE_OUTPUT_INDEX_EMPTY && !index.keys && !index.order);
}

/* No allocation failure may hide a clash: a member of the set's last `count`
 * entries gets its right name or none, and a failed index keeps no memory. */
static void without_memory(size_t count)
{
    const named_entry *set = large_entries + (LARGE_SET - count);
    size_t total = 0, step = 0, at, failures = 0, k;
    int mode;
    for (mode = -1; mode < 2; ++mode) {
        for (at = mode < 0 ? 0 : 1; at <= total; at += mode < 0 ? 1 : step) {
            for (k = 1; k <= 4; ++k) { /* the four members that clash, each in turn the first to ask */
                size_t i = count - 1 - (k + at) % 4;
                xx_archive_output_index index;
                char *got = xx_archive_output_name(set[i].name, 0, 0), *plain = xx_str_dup(got);
                bool clash = i != count - 1;
#if XX_ARCHIVE_OUTPUT_WIDE
                clash = clash || count == LARGE_SET; /* the case variant: member 6 is in the large set only */
#endif
                CHECK(got && plain);
                xx_mem_zero(&index, sizeof(index));
                alloc_calls = 0; fail_at = at; fail_on = mode == 1;
                XX_ARCHIVE_OUTPUT_RESOLVE(got, &index, set, count, i, name, 0, 0, NULL);
                fail_at = 0;
                if (mode < 0 && alloc_calls > total) total = alloc_calls;
                if (!got) ++failures;
                else if (clash) CHECK(strstr(got, "~xx-"));
                else CHECK(!strcmp(got, plain));
                if (index.state == XX_ARCHIVE_OUTPUT_INDEX_FAILED) CHECK(!index.keys && !index.order);
                if (mode < 0) CHECK(got && index.state == XX_ARCHIVE_OUTPUT_INDEX_READY);
                if (mode == 0 && count <= XX_ARCHIVE_OUTPUT_SCAN_MAX && at + 1 < total) CHECK(got); /* one failure: the scan still answers */
                xx_mem_free(got);
                xx_mem_free(plain);
                xx_archive_output_index_free(&index);
            }
            if (mode < 0) { step = total > 400 ? total / 97 : 1; break; }
        }
    }
    CHECK(failures);
}

/* A stop request during the build: the member fails, the index is empty again
 * (not failed) and is built when next asked. */
static size_t polls_left, polls;
static bool stop_observer(const xx_pd_struct *pd, void *user)
{
    (void)pd; (void)user;
    ++polls;
    return !polls_left || !--polls_left;
}
static void stopped_build(void)
{
    size_t total = 0, at = (size_t)-1;
    for (;;) {
        xx_pd_struct pd = xx_pd_init();
        xx_archive_output_index index;
        char *got = xx_archive_output_name("same.txt", 0, 0);
        xx_mem_zero(&index, sizeof(index));
        polls = 0; polls_left = at;
        xx_pd_set_observer(&pd, stop_observer, NULL);
        XX_ARCHIVE_OUTPUT_RESOLVE(got, &index, large_entries, LARGE_SET, 2102, name, 0, 0, &pd);
        xx_pd_set_observer(NULL, NULL, NULL);
        if (!total) {
            total = polls; at = 1;
            CHECK(got && strstr(got, "~xx-") && total > LARGE_SET + 1U && !index.pd); /* the sort polls as well */
        } else {
            CHECK(!got && index.state == XX_ARCHIVE_OUTPUT_INDEX_EMPTY && !index.keys && !index.order);
            got = xx_archive_output_name("same.txt", 0, 0);
            XX_ARCHIVE_OUTPUT_RESOLVE(got, &index, large_entries, LARGE_SET, 2102, name, 0, 0, NULL);
            CHECK(got && strstr(got, "~xx-") && index.state == XX_ARCHIVE_OUTPUT_INDEX_READY);
            at += at + 12U < total ? 211U : 1U;
            if (at + 12U > total && at < total && at > 211U && total - at > 12U) at = total - 12U;
        }
        xx_mem_free(got);
        xx_archive_output_index_free(&index);
        if (at > total) break;
    }
}

/* A small archive whose index fails (its first allocation) and whose scan then
 * runs out of memory as well: the duplicates are still not both plain. */
static void scan_without_memory(void)
{
    const named_entry *set = large_entries + (LARGE_SET - 30U);
    size_t failures = 0, total = 2, at, plain, i, j, n;
    for (at = 2; at <= total; ++at) {
        xx_archive_output_index index;
        char *got = xx_archive_output_name("same.txt", 0, 0);
        CHECK(got);
        xx_mem_zero(&index, sizeof(index));
        alloc_calls = 0; fail_at = 1; fail_too = at; fail_on = false;
        XX_ARCHIVE_OUTPUT_RESOLVE(got, &index, set, 30, 27, name, 0, 0, NULL);
        fail_at = fail_too = 0;
        if (alloc_calls > total) total = alloc_calls;
        CHECK(index.state == XX_ARCHIVE_OUTPUT_INDEX_FAILED);
        if (got) CHECK(strstr(got, "~xx-"));
        else ++failures;
        xx_mem_free(got);
        xx_archive_output_index_free(&index);
    }
    CHECK(failures && total > 30);
    /* the same for a WARC: the parse either fails or moves both bodies */
    {
        static const char *const uris[] = {"http://example/dup", "http://example/one", "http://example/dup", "http://example/two"};
        char archive[4096];
        for (n = i = 0; i < 4; ++i)
            n += (size_t)snprintf(archive + n, sizeof(archive) - n, "WARC/1.0\r\nWARC-Type: response\r\nWARC-Date: 2026-10-20T00:00:00Z\r\nWARC-Record-ID: <urn:test:%u>\r\n"
                                  "WARC-Target-URI: <%s>\r\nContent-Length: 1\r\n\r\nx\r\n\r\n", (unsigned)i, uris[i]);
        failures = 0; total = 1;
        for (i = 0; i <= total; ++i)
            for (j = i ? i + 1 : 0; j <= (i ? total : 0); ++j) {
                xx_io_device *dev = xx_io_mem_open_ro(archive, n);
                xx_warc reader;
                warc_stream *stream = NULL;
                CHECK(dev);
                xx_warc_init(&reader, dev, 0);
                alloc_calls = 0; fail_at = i; fail_too = j; fail_on = false;
                if (warc_parse(&reader.format, &stream, NULL)) {
                    for (plain = at = 0; at < stream->count; ++at) plain += !strcmp(stream->items[at].name, "dup");
                    fail_at = fail_too = 0;
                    CHECK(stream->count < 4 || !plain);
                    warc_stream_free(stream);
                } else ++failures;
                fail_at = fail_too = 0;
                if (!i) total = alloc_calls;
                xx_warc_destroy(&reader);
                CHECK(!xx_io_close(dev));
            }
        CHECK(failures && total > 20);
    }
}

/* A WARC with more than 2048 records keeps its URI paths; only clashing
 * records move to records/<offset>/block.warc. */
static void large_warc(void)
{
    size_t capacity = 2200U * 300U, n = 0, i, count = 0;
    char *archive = (char *)malloc(capacity), uri[80];
    xx_io_device *dev; xx_warc reader; xx_archive_record_state *state; xx_pd_struct pd = xx_pd_init();
    CHECK(archive);
    for (i = 0; i < 2100; ++i) {
        snprintf(uri, sizeof(uri), "http://example/d%u/f%u", (unsigned)(i % 40U), (unsigned)i);
        n = add_record_cap(archive, capacity, n, "response", uri, "x", (unsigned)i);
    }
    n = add_record_cap(archive, capacity, n, "response", "http://example/d3", "file named like a folder", 2100);
    n = add_record_cap(archive, capacity, n, "response", "http://example/dup", "one", 2101);
    n = add_record_cap(archive, capacity, n, "response", "http://example/dup", "two", 2102);
    dev = xx_io_buffer_open_memory(archive, n, 4096); CHECK(dev);
    xx_warc_init(&reader, dev, 0);
    CHECK(xx_warc_get_number_of_archive_records(&reader.format, &pd) == 2103);
    state = xx_warc_create_archive_records_reading(&reader.format, NULL, &pd); CHECK(state);
    do {
        const xx_archive_record *r = xx_warc_get_current_archive_record(&reader.format, state);
        const char *name = xx_archive_record_get_original_name(r);
        CHECK(r && name);
        if (count < 2100) {
            snprintf(uri, sizeof(uri), "d%u/f%u", (unsigned)(count % 40U), (unsigned)count);
            CHECK(!strcmp(name, uri));
        } else CHECK(!strncmp(name, "records/", 8));
        ++count;
    } while (xx_warc_archive_record_move_to_next(&reader.format, state, &pd));
    CHECK(count == 2103);
    xx_warc_free_archive_records_reading(&reader.format, state);
    /* Stopped at any poll, or without memory, the WARC is not opened with a clash left in it. */
    {
        warc_stream *stream = NULL;
        size_t total, at, allocations;
        polls = 0; polls_left = (size_t)-1; alloc_calls = 0;
        xx_pd_set_observer(&pd, stop_observer, NULL);
        CHECK(warc_parse(&reader.format, &stream, &pd)); warc_stream_free(stream);
        total = polls; allocations = alloc_calls;
        CHECK(total >= 4U * 2103U); /* reading a record (2), the index, the lookup */
        for (at = 1; at <= total; at += total / 61U) {
            stream = NULL; polls_left = at;
            CHECK(!warc_parse(&reader.format, &stream, &pd) && !stream);
        }
        polls_left = total; stream = NULL; CHECK(!warc_parse(&reader.format, &stream, &pd) && !stream); /* the last record's poll */
        xx_pd_set_observer(NULL, NULL, NULL);
        for (at = 1; at <= allocations; at += allocations / 61U) {
            size_t plain = 0;
            stream = NULL; alloc_calls = 0; fail_at = at; fail_on = false;
            if (warc_parse(&reader.format, &stream, NULL)) {
                for (i = 0; i < stream->count; ++i) plain += !strcmp(stream->items[i].name, "dup");
                CHECK(plain <= 1); warc_stream_free(stream);
            }
            fail_at = 0;
        }
    }
    xx_warc_destroy(&reader); CHECK(!xx_io_close(dev));
    free(archive);
}
int main(void)
{
    mapped("A\xa5\x8f\x8f" "EU\x8f\xa5.SAM", 437, 0, "A\xc3\x91\xc3\x85\xc3\x85" "EU\xc3\x85\xc3\x91.SAM");
    mapped("Fran\xe7" "ais.mbm", 1252, 0, "Fran\xc3\xa7" "ais.mbm");
    mapped("Portugu\xea" "s/amftp.catalog", 28591, 0, "Portugu\xc3\xaa" "s/amftp.catalog");
    mapped("_\xd7" "Link.txt", 1252, 0, "_\xc3\x97" "Link.txt");
    mapped("Fran\xc3\xa7" "ais.mbm", 1252, 0, "Fran\xc3\xa7" "ais.mbm");
    mapped("bad\x81.txt", 1252, 0, "bad%81.txt");
    mapped("x%3A.txt", 0, 0, "x%253A.txt");
    mapped("file~xx-00000000", 0, 0, "file%7Exx-00000000");
    mapped("\\folder\\file", 0, XX_ARCHIVE_NAME_ROOTED, "folder/file");
    refused("../outside", 0); refused("safe/../../outside", 0);
    refused("safe\\..\\outside", 0); refused("/../outside", XX_ARCHIVE_NAME_ROOTED);
    refused("C:\\..\\outside", XX_ARCHIVE_NAME_DRIVE); refused("C:\\..\\outside", 0);
    refused("/outside", 0); refused("\\outside", 0);
    refused("\\\\server\\share\\file", XX_ARCHIVE_NAME_ROOTED);
    refused("//?/C:/file", XX_ARCHIVE_NAME_ROOTED | XX_ARCHIVE_NAME_DRIVE);
#ifdef _WIN32
    /* '_' stands for a character that no file name on Windows can hold; a
     * drive becomes a folder that way. */
    mapped("bad\nname", 0, 0, "bad_name");
    mapped(":patch.c", 0, 0, "_patch.c");
    mapped("a<b>c\"d|e?f*g", 0, 0, "a_b_c_d_e_f_g");
    mapped("C:outside", 0, 0, "C_outside");
    mapped("C:\\win\\x:y", 0, 0, "C_/win/x_y");
    mapped("C:x", 0, XX_ARCHIVE_NAME_DRIVE, "x");
    mapped("C:\\x", 0, XX_ARCHIVE_NAME_DRIVE_FOLDER, "C_/x");
    mapped("CON.txt", 0, 0, "%43ON.txt");
    mapped("COM1", 0, 0, "%43OM1");
    mapped("CONIN$", 0, 0, "%43ONIN$");
    mapped("COM\xc2\xb9.txt", 0, 0, "%43OM\xc2\xb9.txt");
    mapped("tail. ", 0, 0, "tail.%20");
#else
    refused("bad\nname", 0); refused("C:outside", 0);
    mapped(":patch.c", 0, 0, ":patch.c");
#endif
    {
        const struct { const char *name; } entries[] = {{"dir"}, {"dir/child"}, {"Dir"}, {"dir~xx-00000000"}};
        xx_archive_output_index index;
        char *a = xx_archive_output_name(entries[0].name, 0, 0);
        char *b = xx_archive_output_name(entries[3].name, 0, 0);
        char *c = xx_archive_output_name(entries[1].name, 0, 0);
        xx_mem_zero(&index, sizeof(index));
        XX_ARCHIVE_OUTPUT_RESOLVE(a, &index, entries, 4, 0, name, 0, 0, NULL);
        CHECK(a && !strcmp(a, "dir~xx-00000000") && strcmp(a, b));
        XX_ARCHIVE_OUTPUT_RESOLVE(c, &index, entries, 4, 1, name, 0, 0, NULL);
        CHECK(c && !strcmp(c, "dir/child")); /* the member inside keeps its path */
        xx_mem_free(a);
        /* No index: small archives fall back to the exact per-member scan. */
        a = xx_archive_output_name(entries[0].name, 0, 0);
        xx_archive_output_index_fail(&index);
        XX_ARCHIVE_OUTPUT_RESOLVE(a, &index, entries, 4, 0, name, 0, 0, NULL);
        CHECK(a && !strcmp(a, "dir~xx-00000000"));
        xx_archive_output_index_free(&index);
        xx_mem_free(a); xx_mem_free(b); xx_mem_free(c);
    }
    large_set();
    without_memory(30);
    without_memory(LARGE_SET);
    stopped_build();
    scan_without_memory();
    large_warc();
    {
        char archive[16000], names[6][100]; size_t n = 0, i = 0, j;
        const char *uris[] = {"http://example/a", "http://example/a/b", "http://example/a/", "http://example/A", "http://example/a", "http://example"};
        const char *bodies[] = {"one", "two", "three", "four", "five", "six"};
        xx_io_device *dev; xx_warc reader; xx_archive_record_state *state; xx_pd_struct pd = xx_pd_init();
        for (i = 0; i < 6; ++i) n = add_record(archive, n, i == 1 ? "resource" : "response", uris[i], bodies[i], (unsigned)i);
        n = add_record(archive, n, "warcinfo", "http://example/info", "metadata", 6);
        n = add_record(archive, n, "response", "http://example/../escape", "unsafe", 7);
        dev = xx_io_buffer_open_memory(archive, n, 4096); CHECK(dev);
        xx_warc_init(&reader, dev, 0); CHECK(xx_warc_check_is_valid(&reader.format, &pd));
        CHECK(xx_warc_get_number_of_archive_records(&reader.format, &pd) == 6);
        state = xx_warc_create_archive_records_reading(&reader.format, NULL, &pd); CHECK(state);
        i = 0;
        do {
            const xx_archive_record *r = xx_warc_get_current_archive_record(&reader.format, state);
            const char *name = xx_archive_record_get_original_name(r);
            CHECK(r && name && strlen(name) < sizeof(names[0]));
            if (i == 0 || i == 2 || i == 4) CHECK(!strncmp(name, "records/", 8));
            if (i == 1) CHECK(!strcmp(name, "a/b"));
            CHECK(!strcmp(xx_archive_record_get_meta_str(r, XX_META_ID_COMMENT), uris[i]));
            CHECK(xx_archive_record_get_meta_str(r, XX_META_ID_EXTRA_FIELD));
            CHECK(r->compressed_size == (int64_t)strlen(bodies[i]));
            CHECK(!memcmp(archive + r->data_offset, bodies[i], strlen(bodies[i])));
            for (j = 0; j < i; ++j) CHECK(strcmp(names[j], name));
            strcpy(names[i++], name);
            CHECK(xx_warc_unpack_current_archive_record(&reader.format, state, &pd));
        } while (xx_warc_archive_record_move_to_next(&reader.format, state, &pd));
        CHECK(i == 6); xx_warc_free_archive_records_reading(&reader.format, state);
        xx_warc_destroy(&reader); CHECK(!xx_io_close(dev));
        dev = xx_io_buffer_open_memory(archive, n - 1, 4096); CHECK(dev);
        xx_warc_init(&reader, dev, 0); CHECK(!xx_warc_check_is_valid(&reader.format, &pd));
        xx_warc_destroy(&reader); CHECK(!xx_io_close(dev));
    }
    puts("legacy output names and WARC records: OK"); return 0;
}
