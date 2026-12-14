#include "s2w/match/json.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- writing ------------------------------------------------------------ */

static void append(std::vector<char> *out, const char *text, size_t len) {
    out->insert(out->end(), text, text + len);
}

void s2w_json_raw(std::vector<char> *out, const char *text) {
    append(out, text, strlen(text));
}

void s2w_json_int(std::vector<char> *out, int64_t value) {
    char buf[24];

    append(out, buf, (size_t)snprintf(buf, sizeof buf, "%" PRId64, value));
}

void s2w_json_uint(std::vector<char> *out, uint64_t value) {
    char buf[24];

    append(out, buf, (size_t)snprintf(buf, sizeof buf, "%" PRIu64, value));
}

void s2w_json_bool(std::vector<char> *out, bool value) {
    s2w_json_raw(out, value ? "true" : "false");
}

void s2w_json_string(std::vector<char> *out, const char *text, size_t len) {
    out->push_back('"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        char buf[8];

        if (c == '"' || c == '\\') {
            out->push_back('\\');
            out->push_back((char)c);
        } else if (c == '\n') {
            s2w_json_raw(out, "\\n");
        } else if (c == '\t') {
            s2w_json_raw(out, "\\t");
        } else if (c < 0x20 || c > 0x7e || c == '<' || c == '>' || c == '&') {
            snprintf(buf, sizeof buf, "\\u%04x", c);
            s2w_json_raw(out, buf);
        } else {
            out->push_back((char)c);
        }
    }
    out->push_back('"');
}

void s2w_json_cstring(std::vector<char> *out, const char *text) {
    s2w_json_string(out, text, strlen(text));
}

void s2w_json_hex64(std::vector<char> *out, uint64_t value) {
    char buf[24];

    append(out, buf, (size_t)snprintf(buf, sizeof buf, "\"%016" PRIx64 "\"", value));
}

void s2w_json_key(std::vector<char> *out, const char *key) {
    s2w_json_cstring(out, key);
    out->push_back(':');
}

/* ---- reading ------------------------------------------------------------ */

#define MAX_DEPTH 64

static const char *skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    return p;
}

/* Past the string starting at p (a quote), or NULL. */
static const char *skip_string(const char *p, const char *end) {
    for (p++; p < end; p++) {
        if (*p == '"')
            return p + 1;
        if ((unsigned char)*p < 0x20)
            return NULL;
        if (*p == '\\' && ++p == end)
            return NULL;
    }
    return NULL;
}

/* Past the value starting at p (no leading whitespace), or NULL. */
static const char *skip_value(const char *p, const char *end, int depth) {
    if (p >= end || depth > MAX_DEPTH)
        return NULL;
    if (*p == '"')
        return skip_string(p, end);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';

        p = skip_ws(p + 1, end);
        if (p < end && *p == close)
            return p + 1;
        for (;;) {
            if (close == '}') {
                if (p >= end || *p != '"' || (p = skip_string(p, end)) == NULL)
                    return NULL;
                p = skip_ws(p, end);
                if (p >= end || *p != ':')
                    return NULL;
                p = skip_ws(p + 1, end);
            }
            if ((p = skip_value(p, end, depth + 1)) == NULL)
                return NULL;
            p = skip_ws(p, end);
            if (p < end && *p == close)
                return p + 1;
            if (p >= end || *p != ',')
                return NULL;
            p = skip_ws(p + 1, end);
        }
    }
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
        const char *start = p;

        while (p < end && (*p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E' ||
                           (*p >= '0' && *p <= '9')))
            p++;
        return p > start ? p : NULL;
    }
    static const char *const words[] = {"true", "false", "null"};

    for (int i = 0; i < 3; i++) {
        size_t n = strlen(words[i]);

        if ((size_t)(end - p) >= n && memcmp(p, words[i], n) == 0)
            return p + n;
    }
    return NULL;
}

S2wJsonSpan s2w_json_span(const char *text, size_t len) {
    S2wJsonSpan s;
    const char *end = text + len;

    text = skip_ws(text, end);
    while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' ||
                          end[-1] == '\r'))
        end--;
    s.text = text;
    s.len = (size_t)(end - text);
    return s;
}

static S2wJsonSpan none(void) {
    S2wJsonSpan s;

    s.text = NULL;
    s.len = 0;
    return s;
}

/*
 * Walks the members (object) or elements (array) of `container`; stops at
 * member `key` or element `index`. Returns its value, or none.
 */
static S2wJsonSpan walk(S2wJsonSpan container, const char *key, size_t index) {
    const char *p = container.text;
    const char *end;
    char close;

    if (p == NULL || container.len == 0 || (*p != '{' && *p != '['))
        return none();
    end = p + container.len;
    close = *p == '{' ? '}' : ']';
    if ((key != NULL) != (close == '}'))
        return none();
    p = skip_ws(p + 1, end);
    if (p < end && *p == close)
        return none();
    for (size_t i = 0;; i++) {
        bool match = key == NULL && i == index;
        const char *value;

        if (key != NULL) {
            const char *k = p;
            size_t n = strlen(key);

            if (p >= end || *p != '"' || (p = skip_string(p, end)) == NULL)
                return none();
            match = (size_t)(p - k) == n + 2 && memcmp(k + 1, key, n) == 0;
            p = skip_ws(p, end);
            if (p >= end || *p != ':')
                return none();
            p = skip_ws(p + 1, end);
        }
        value = p;
        if ((p = skip_value(p, end, 1)) == NULL)
            return none();
        if (match) {
            S2wJsonSpan s;

            s.text = value;
            s.len = (size_t)(p - value);
            return s;
        }
        p = skip_ws(p, end);
        if (p >= end || *p != ',')
            return none();
        p = skip_ws(p + 1, end);
    }
}

S2wJsonSpan s2w_json_member(S2wJsonSpan object, const char *key) {
    return walk(object, key, 0);
}

S2wJsonSpan s2w_json_element(S2wJsonSpan array, size_t index) {
    return walk(array, NULL, index);
}

long s2w_json_elements(S2wJsonSpan array, S2wJsonSpan *out, size_t max) {
    const char *p = array.text;
    const char *end;
    size_t n = 0;

    if (p == NULL || array.len == 0 || *p != '[')
        return -1;
    end = p + array.len;
    p = skip_ws(p + 1, end);
    if (p < end && *p == ']')
        return 0;
    for (;;) {
        const char *value = p;

        if ((p = skip_value(p, end, 1)) == NULL)
            return -1;
        if (n < max) {
            out[n].text = value;
            out[n].len = (size_t)(p - value);
        }
        n++;
        p = skip_ws(p, end);
        if (p < end && *p == ']')
            return (long)n;
        if (p >= end || *p != ',')
            return -1;
        p = skip_ws(p + 1, end);
    }
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Decodes a string value into `out` (no NUL). False if it is not a well-formed string. */
static bool decode(S2wJsonSpan v, std::vector<char> *out) {
    const char *p = v.text;
    const char *end = p + v.len;

    out->clear();
    if (p == NULL || v.len < 2 || *p != '"' || end[-1] != '"' || skip_string(p, end) != end)
        return false;
    for (p++, end--; p < end; p++) {
        uint32_t cp = 0;

        if (*p != '\\') {
            out->push_back(*p);
            continue;
        }
        p++;
        switch (*p) {
        case '"': case '\\': case '/': out->push_back(*p); continue;
        case 'b': out->push_back('\b'); continue;
        case 'f': out->push_back('\f'); continue;
        case 'n': out->push_back('\n'); continue;
        case 'r': out->push_back('\r'); continue;
        case 't': out->push_back('\t'); continue;
        case 'u': break;
        default: return false;
        }
        if (end - p < 5)
            return false;
        for (int k = 1; k <= 4; k++) {
            int d = hex_digit(p[k]);

            if (d < 0)
                return false;
            cp = cp * 16 + (uint32_t)d;
        }
        p += 4;
        /* The writer escapes single bytes as \u00XX: give back the byte. */
        if (cp < 0x100) {
            out->push_back((char)cp);
        } else if (cp < 0x800) {
            out->push_back((char)(0xc0 | (cp >> 6)));
            out->push_back((char)(0x80 | (cp & 0x3f)));
        } else {
            out->push_back((char)(0xe0 | (cp >> 12)));
            out->push_back((char)(0x80 | ((cp >> 6) & 0x3f)));
            out->push_back((char)(0x80 | (cp & 0x3f)));
        }
    }
    return true;
}

bool s2w_json_get_text(S2wJsonSpan value, std::vector<char> *out) {
    if (!decode(value, out))
        return false;
    out->push_back('\0');
    return true;
}

bool s2w_json_get_string(S2wJsonSpan value, char *out, size_t size) {
    std::vector<char> text;

    if (size == 0 || !decode(value, &text) || text.size() >= size ||
        memchr(text.data(), '\0', text.size()) != NULL)
        return false;
    memcpy(out, text.data(), text.size());
    out[text.size()] = '\0';
    return true;
}

bool s2w_json_get_int(S2wJsonSpan value, int64_t *out) {
    const char *p = value.text;
    const char *end = p + value.len;
    bool negative = false;
    uint64_t n = 0;

    if (p == NULL || value.len == 0)
        return false;
    if (*p == '-') {
        negative = true;
        p++;
    }
    if (p == end)
        return false;
    for (; p < end; p++) {
        if (*p < '0' || *p > '9' || n > (UINT64_C(1) << 63) / 10)
            return false;
        n = n * 10 + (uint64_t)(*p - '0');
    }
    if (n > (negative ? (UINT64_C(1) << 63) : (uint64_t)INT64_MAX))
        return false;
    *out = negative ? (int64_t)(0 - n) : (int64_t)n;
    return true;
}

bool s2w_json_get_bool(S2wJsonSpan value, bool *out) {
    if (value.text != NULL && value.len == 4 && memcmp(value.text, "true", 4) == 0)
        *out = true;
    else if (value.text != NULL && value.len == 5 && memcmp(value.text, "false", 5) == 0)
        *out = false;
    else
        return false;
    return true;
}

bool s2w_json_get_hex64(S2wJsonSpan value, uint64_t *out) {
    uint64_t n = 0;

    if (value.text == NULL || value.len != 18 || value.text[0] != '"' || value.text[17] != '"')
        return false;
    for (int i = 1; i <= 16; i++) {
        int d = hex_digit(value.text[i]);

        if (d < 0)
            return false;
        n = n * 16 + (uint64_t)d;
    }
    *out = n;
    return true;
}
