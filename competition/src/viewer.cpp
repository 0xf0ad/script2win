#include "s2w/match/viewer.h"

#include <stdio.h>
#include <string.h>

/* viewer/viewer.html, compiled in by competition/embed.cmake. */
extern const unsigned char s2w_viewer_html[];
extern const size_t s2w_viewer_html_size;

/* The empty element the data goes into; it appears once in the page. */
static const char marker[] = "<script type=\"text/plain\" id=\"s2w-data\" data-kind=\"none\">"
                             "</script>";

int s2w_viewer_page(S2wViewerData kind, const char *data, size_t len, std::vector<char> *out,
                    char *error, size_t error_size) {
    static const char *const kinds[] = {"none", "replay", "tournament"};
    const char *page = (const char *)s2w_viewer_html;
    const char *at = NULL;
    char open[128];
    size_t n = strlen(marker);

    for (size_t i = 0; i + n <= s2w_viewer_html_size && at == NULL; i++)
        if (memcmp(page + i, marker, n) == 0)
            at = page + i;
    if (at == NULL) {
        snprintf(error, error_size, "the built-in viewer has no place for data");
        return -1;
    }
    if (len > 0 && memchr(data, '<', len) != NULL) {
        snprintf(error, error_size, "the data holds a '<': it was not written by script2win");
        return -1;
    }
    snprintf(open, sizeof open, "<script type=\"text/plain\" id=\"s2w-data\" data-kind=\"%s\">",
             kinds[kind]);
    out->assign(page, at);
    out->insert(out->end(), open, open + strlen(open));
    out->insert(out->end(), data, data + len);
    out->insert(out->end(), at + n - strlen("</script>"), page + s2w_viewer_html_size);
    return 0;
}
