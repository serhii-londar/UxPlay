/* Build & run: cc -std=c11 -Wall -Wextra -Werror -I lib tests/test_reverse_http.c -o /tmp/t && /tmp/t */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "reverse_http.h"

static void
test_valid_frames(void)
{
    reverse_http_frame_t frame;

    /* 1. Simple response with Content-Length: 0 */
    const char *ok_zero = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    assert(reverse_http_parse_frame(ok_zero, strlen(ok_zero), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.junk_offset == 0);
    assert(frame.header_len == strlen(ok_zero));
    assert(frame.body_len == 0);
    assert(frame.total_consumed == strlen(ok_zero));

    /* 2. EVENT with body and case-insensitive Content-Length + whitespace */
    const char *ev = "EVENT/1.0 200 OK\r\ncontent-length:   11  \r\n\r\nhello world";
    assert(reverse_http_parse_frame(ev, strlen(ev), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.junk_offset == 0);
    assert(frame.body_len == 11);
    assert(frame.header_len == strlen(ev) - 11);
    assert(memcmp(ev + frame.header_len, "hello world", 11) == 0);
    assert(frame.total_consumed == strlen(ev));

    /* 3. Omitted Content-Length defaults to 0 */
    const char *no_cl = "HTTP/1.1 200 OK\r\nServer: AirTunes/220.68\r\n\r\n";
    assert(reverse_http_parse_frame(no_cl, strlen(no_cl), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.body_len == 0);
    assert(frame.total_consumed == strlen(no_cl));

    /* 4. Leading control/whitespace junk skipped accurately */
    const char *with_junk = "\r\n\x01HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi";
    assert(reverse_http_parse_frame(with_junk, strlen(with_junk), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.junk_offset == 3);
    assert(frame.body_len == 2);
    assert(frame.total_consumed == strlen(with_junk));
    assert(memcmp(with_junk + frame.junk_offset, "HTTP/1.1", 8) == 0);
    assert(memcmp(with_junk + frame.junk_offset + frame.header_len, "hi", 2) == 0);

    /* 5. Two pipelined frames in one buffer */
    const char *piped =
        "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabc"
        "EVENT/1.0 200 OK\r\nContent-Length: 2\r\n\r\nxy";
    size_t total = strlen(piped);
    assert(reverse_http_parse_frame(piped, total, REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.body_len == 3);
    assert(memcmp(piped + frame.header_len, "abc", 3) == 0);
    size_t consumed1 = frame.total_consumed;
    assert(reverse_http_parse_frame(piped + consumed1, total - consumed1, REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.body_len == 2);
    assert(memcmp(piped + consumed1 + frame.header_len, "xy", 2) == 0);
    assert(consumed1 + frame.total_consumed == total);

    /* 6. Header containing Content-Length as a substring is NOT misparsed */
    const char *sub_hdr =
        "HTTP/1.1 200 OK\r\n"
        "X-Content-Length: 999999999\r\n"
        "X-Note: Content-Length: 999999999\r\n\r\n";
    assert(reverse_http_parse_frame(sub_hdr, strlen(sub_hdr), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.body_len == 0);

    /* 7. Exact max_frame_len boundary succeeds */
    const char *hdr = "EVENT/1.0 200 OK\r\nContent-Length: 4\r\n\r\n1234";
    assert(reverse_http_parse_frame(hdr, strlen(hdr), strlen(hdr), &frame) == REVERSE_HTTP_OK);
    assert(frame.body_len == 4);
    assert(frame.total_consumed == strlen(hdr));
}

static void
test_incomplete_frames(void)
{
    reverse_http_frame_t frame;

    assert(reverse_http_parse_frame("", 0, REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_INCOMPLETE);

    const char *partial_hdr = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n";
    assert(reverse_http_parse_frame(partial_hdr, strlen(partial_hdr), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_INCOMPLETE);

    const char *partial_body = "EVENT/1.0 200 OK\r\nContent-Length: 10\r\n\r\n1234";
    assert(reverse_http_parse_frame(partial_body, strlen(partial_body), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_INCOMPLETE);

    const char *small_junk = "\r\n  ";
    assert(reverse_http_parse_frame(small_junk, strlen(small_junk), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_INCOMPLETE);
}

static void
test_oversized_and_overflow_content_length(void)
{
    reverse_http_frame_t frame;

    /* One byte over max_frame_len */
    const char *exact = "EVENT/1.0 200 OK\r\nContent-Length: 4\r\n\r\n1234";
    assert(reverse_http_parse_frame(exact, strlen(exact), strlen(exact) - 1, &frame) == REVERSE_HTTP_ERROR);

    /* Exceeds MAX_EVENT_DATA (4095) */
    const char *too_big = "EVENT/1.0 200 OK\r\nContent-Length: 5000\r\n\r\n";
    assert(reverse_http_parse_frame(too_big, strlen(too_big), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* SIZE_MAX wrap-around attack: hl + SIZE_MAX would wrap to hl - 1 */
    const char *size_max = "EVENT/1.0 200 OK\r\nContent-Length: 18446744073709551615\r\n\r\n";
    assert(reverse_http_parse_frame(size_max, strlen(size_max), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Huge 30-digit number (strtoul ERANGE) */
    const char *huge = "EVENT/1.0 200 OK\r\nContent-Length: 999999999999999999999999999999\r\n\r\n";
    assert(reverse_http_parse_frame(huge, strlen(huge), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* 32-bit wrap-around value */
    const char *u32_max = "EVENT/1.0 200 OK\r\nContent-Length: 4294967295\r\n\r\n";
    assert(reverse_http_parse_frame(u32_max, strlen(u32_max), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);
}

static void
test_malformed_frames(void)
{
    reverse_http_frame_t frame;

    /* Negative Content-Length (strtoul silently wrapped to ULONG_MAX) */
    const char *neg = "EVENT/1.0 200 OK\r\nContent-Length: -1\r\n\r\n";
    assert(reverse_http_parse_frame(neg, strlen(neg), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Plus sign */
    const char *plus = "EVENT/1.0 200 OK\r\nContent-Length: +5\r\n\r\n12345";
    assert(reverse_http_parse_frame(plus, strlen(plus), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Empty value */
    const char *empty_val = "EVENT/1.0 200 OK\r\nContent-Length:   \r\n\r\n";
    assert(reverse_http_parse_frame(empty_val, strlen(empty_val), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Non-numeric value */
    const char *alpha = "EVENT/1.0 200 OK\r\nContent-Length: abc\r\n\r\n";
    assert(reverse_http_parse_frame(alpha, strlen(alpha), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Trailing garbage after digits */
    const char *trailing = "EVENT/1.0 200 OK\r\nContent-Length: 5abc\r\n\r\n12345";
    assert(reverse_http_parse_frame(trailing, strlen(trailing), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Comma-separated values */
    const char *comma = "EVENT/1.0 200 OK\r\nContent-Length: 5, 5\r\n\r\n12345";
    assert(reverse_http_parse_frame(comma, strlen(comma), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Duplicate Content-Length headers (smuggling) */
    const char *dup_diff =
        "EVENT/1.0 200 OK\r\nContent-Length: 2\r\nContent-Length: 5\r\n\r\n12345";
    assert(reverse_http_parse_frame(dup_diff, strlen(dup_diff), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    const char *dup_same =
        "EVENT/1.0 200 OK\r\nContent-Length: 2\r\nContent-Length: 2\r\n\r\n12";
    assert(reverse_http_parse_frame(dup_same, strlen(dup_same), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Short header "\r\n\r\n" that previously caused unsigned underflow (hl - 15) */
    const char *bare_crlf = "X\r\n\r\n";
    assert(reverse_http_parse_frame(bare_crlf, strlen(bare_crlf), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.header_len == 5 && frame.body_len == 0);

    /* Embedded NUL inside headers */
    const char nul_hdr[] = "HTTP/1.1 200 OK\r\n\0Content-Length: 0\r\n\r\n";
    assert(reverse_http_parse_frame(nul_hdr, sizeof(nul_hdr) - 1, REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);

    /* Full buffer of incomplete headers (no \r\n\r\n) must error instead of stalling */
    char long_hdr[64];
    memset(long_hdr, 'A', sizeof(long_hdr));
    assert(reverse_http_parse_frame(long_hdr, sizeof(long_hdr), sizeof(long_hdr), &frame) == REVERSE_HTTP_ERROR);

    /* Full buffer of leading junk must error instead of stalling */
    char all_junk[64];
    memset(all_junk, ' ', sizeof(all_junk));
    assert(reverse_http_parse_frame(all_junk, sizeof(all_junk), sizeof(all_junk), &frame) == REVERSE_HTTP_ERROR);

    /* High-bit bytes (0x80..0xFF) are NOT treated as ASCII control junk */
    const char high_bit[] = { (char)0x80, (char)0xff, 'A', '\r', '\n', '\r', '\n' };
    assert(reverse_http_parse_frame(high_bit, sizeof(high_bit), REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_OK);
    assert(frame.junk_offset == 0);

    /* Null/zero guardrails */
    assert(reverse_http_parse_frame(NULL, 10, REVERSE_HTTP_MAX_FRAME_LEN, &frame) == REVERSE_HTTP_ERROR);
    assert(reverse_http_parse_frame(neg, strlen(neg), 0, &frame) == REVERSE_HTTP_ERROR);
    assert(reverse_http_parse_frame(neg, strlen(neg), REVERSE_HTTP_MAX_FRAME_LEN, NULL) == REVERSE_HTTP_ERROR);
}

int main(void)
{
    test_valid_frames();
    test_incomplete_frames();
    test_oversized_and_overflow_content_length();
    test_malformed_frames();
    puts("reverse_http: ok");
    return 0;
}
