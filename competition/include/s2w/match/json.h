/*
 * Just enough JSON for replays and tournament results: a writer that
 * appends to a byte vector, and a reader that looks things up in one line
 * of JSON without building a tree.
 *
 * The writer escapes <, > and & in strings, so its output can be put inside
 * an HTML <script> element as it is.
 *
 * The reader works on spans of the original text. It checks the structure
 * of what it walks through but does not validate a whole document; numbers
 * are whole numbers only, which is all these files hold.
 */
#ifndef S2W_MATCH_JSON_H
#define S2W_MATCH_JSON_H

#include <stddef.h>
#include <stdint.h>

#include <vector>

/* ---- writing ------------------------------------------------------------ */

void s2w_json_raw(std::vector<char> *out, const char *text);
void s2w_json_int(std::vector<char> *out, int64_t value);
void s2w_json_uint(std::vector<char> *out, uint64_t value);
void s2w_json_bool(std::vector<char> *out, bool value);
/* A quoted string from `len` bytes; bytes that are not printable ASCII become \u00XX. */
void s2w_json_string(std::vector<char> *out, const char *text, size_t len);
void s2w_json_cstring(std::vector<char> *out, const char *text);
/* A 64-bit value as a quoted 16-digit hex string (JavaScript numbers hold only 53 bits). */
void s2w_json_hex64(std::vector<char> *out, uint64_t value);
/* `"key":` */
void s2w_json_key(std::vector<char> *out, const char *key);

/* ---- reading ------------------------------------------------------------ */

typedef struct S2wJsonSpan {
    const char *text; /* NULL: not found */
    size_t len;
} S2wJsonSpan;

/* The whole of `len` bytes as a span, leading and trailing whitespace dropped. */
S2wJsonSpan s2w_json_span(const char *text, size_t len);

/* The value of member `key` of an object, or a span with text NULL. */
S2wJsonSpan s2w_json_member(S2wJsonSpan object, const char *key);

/* Element `index` of an array, or a span with text NULL. */
S2wJsonSpan s2w_json_element(S2wJsonSpan array, size_t index);

/*
 * Every element of an array, in one pass: the first `max` go into `out`.
 * Returns how many elements there are (even beyond `max`), or -1 if `array`
 * is not an array.
 */
long s2w_json_elements(S2wJsonSpan array, S2wJsonSpan *out, size_t max);

/* The value as a string (escapes decoded, at most size - 1 bytes). False if not a string
 * or too long. */
bool s2w_json_get_string(S2wJsonSpan value, char *out, size_t size);
/* The same, into a vector, NUL-terminated. */
bool s2w_json_get_text(S2wJsonSpan value, std::vector<char> *out);
bool s2w_json_get_int(S2wJsonSpan value, int64_t *out);
bool s2w_json_get_bool(S2wJsonSpan value, bool *out);
/* A string written by s2w_json_hex64. */
bool s2w_json_get_hex64(S2wJsonSpan value, uint64_t *out);

#endif
