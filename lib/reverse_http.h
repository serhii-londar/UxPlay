/*
 * Bounded reverse-HTTP / PTTH EVENT frame parser (ScreenMirror#204).
 *
 * Parses one complete HTTP/1.1 or EVENT/1.0 message from a caller-owned
 * buffer of length `datalen`, enforcing a strict upper bound `max_frame_len`
 * so an untrusted peer cannot cause integer overflow, out-of-bounds reads,
 * or unbounded buffering via an oversized or malformed Content-Length header.
 *
 * Header-only, no allocation, and no platform-specific calls, so it can be
 * unit-tested standalone (tests/test_reverse_http.c) under -Wall -Wextra -Werror
 * and AddressSanitizer/UBSan.
 */
#ifndef REVERSE_HTTP_H
#define REVERSE_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Fits in MAX_EVENT_DATA (4096) with room for a trailing NUL byte. */
#define REVERSE_HTTP_MAX_FRAME_LEN 4095u

typedef enum {
    REVERSE_HTTP_INCOMPLETE = 0,
    REVERSE_HTTP_OK = 1,
    REVERSE_HTTP_ERROR = -1
} reverse_http_status_t;

typedef struct {
    size_t junk_offset;
    size_t header_len;
    size_t body_len;
    size_t total_consumed;
} reverse_http_frame_t;

static inline unsigned char
reverse_http_ascii_lower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static inline bool
reverse_http_ascii_eq_ci(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (reverse_http_ascii_lower((unsigned char)a[i]) !=
            reverse_http_ascii_lower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

/* Parse a strict non-negative base-10 Content-Length value in [val, val + len),
 * rejecting empty strings, signs, non-digits, trailing garbage, and values > max_val. */
static inline bool
reverse_http_parse_content_length(const char *val, size_t len, size_t max_val, size_t *out_len)
{
    size_t i = 0;
    while (i < len && (val[i] == ' ' || val[i] == '\t')) {
        i++;
    }
    if (i >= len || val[i] < '0' || val[i] > '9') {
        return false;
    }

    size_t acc = 0;
    while (i < len && val[i] >= '0' && val[i] <= '9') {
        size_t digit = (size_t)(val[i] - '0');
        if (digit > max_val || acc > (max_val - digit) / 10u) {
            return false;
        }
        acc = acc * 10u + digit;
        i++;
    }

    while (i < len && (val[i] == ' ' || val[i] == '\t')) {
        i++;
    }
    if (i != len) {
        return false;
    }

    *out_len = acc;
    return true;
}

static inline reverse_http_status_t
reverse_http_parse_frame(const char *data, size_t datalen, size_t max_frame_len,
                         reverse_http_frame_t *out)
{
    if (!out || max_frame_len == 0 || (datalen > 0 && !data)) {
        return REVERSE_HTTP_ERROR;
    }
    out->junk_offset = 0;
    out->header_len = 0;
    out->body_len = 0;
    out->total_consumed = 0;

    if (datalen == 0) {
        return REVERSE_HTTP_INCOMPLETE;
    }

    /* Skip leading ASCII control/whitespace bytes (unsigned char avoids sign-extension). */
    size_t junk_offset = 0;
    while (junk_offset < datalen) {
        unsigned char c = (unsigned char)data[junk_offset];
        if (c <= 0x20u || c == 0x7fu) {
            junk_offset++;
        } else {
            break;
        }
    }

    if (junk_offset == datalen) {
        return (datalen >= max_frame_len) ? REVERSE_HTTP_ERROR : REVERSE_HTTP_INCOMPLETE;
    }

    const char *actual = data + junk_offset;
    size_t actual_len = datalen - junk_offset;

    /* Locate end of headers ("\r\n\r\n") within actual_len; reject embedded NULs. */
    bool found_end = false;
    size_t header_end_pos = 0;
    for (size_t i = 0; i < actual_len; i++) {
        if (actual[i] == '\0') {
            return REVERSE_HTTP_ERROR;
        }
        if (i + 3 < actual_len &&
            actual[i] == '\r' && actual[i + 1] == '\n' &&
            actual[i + 2] == '\r' && actual[i + 3] == '\n') {
            header_end_pos = i;
            found_end = true;
            break;
        }
    }

    if (!found_end) {
        return (actual_len >= max_frame_len) ? REVERSE_HTTP_ERROR : REVERSE_HTTP_INCOMPLETE;
    }

    size_t hl = header_end_pos + 4;
    if (hl > max_frame_len || header_end_pos == 0) {
        return REVERSE_HTTP_ERROR;
    }

    /* Walk header lines strictly after the start line up to header_end_pos. */
    size_t pos = 0;
    bool seen_start_line = false;
    bool seen_content_length = false;
    size_t bl = 0;

    while (pos < header_end_pos) {
        size_t line_end = pos;
        while (line_end + 1 < header_end_pos &&
               !(actual[line_end] == '\r' && actual[line_end + 1] == '\n')) {
            line_end++;
        }
        /* The final header line before \r\n\r\n ends right at header_end_pos. */
        size_t next_pos;
        if (line_end + 1 < header_end_pos &&
            actual[line_end] == '\r' && actual[line_end + 1] == '\n') {
            next_pos = line_end + 2;
        } else {
            line_end = header_end_pos;
            next_pos = header_end_pos;
        }

        size_t line_len = line_end - pos;
        if (!seen_start_line) {
            if (line_len == 0) {
                return REVERSE_HTTP_ERROR;
            }
            seen_start_line = true;
        } else if (line_len >= 15 &&
                   reverse_http_ascii_eq_ci(actual + pos, "Content-Length:", 15)) {
            if (seen_content_length) {
                return REVERSE_HTTP_ERROR;
            }
            size_t max_body = max_frame_len - hl;
            if (!reverse_http_parse_content_length(actual + pos + 15, line_len - 15,
                                                   max_body, &bl)) {
                return REVERSE_HTTP_ERROR;
            }
            seen_content_length = true;
        }
        pos = next_pos;
    }

    /* hl <= max_frame_len and bl <= max_frame_len - hl, so hl + bl cannot overflow. */
    size_t total_msg_len = hl + bl;
    if (actual_len < total_msg_len) {
        return REVERSE_HTTP_INCOMPLETE;
    }

    out->junk_offset = junk_offset;
    out->header_len = hl;
    out->body_len = bl;
    out->total_consumed = junk_offset + total_msg_len;
    return REVERSE_HTTP_OK;
}

#endif /* REVERSE_HTTP_H */
