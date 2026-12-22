/*
 * The match viewer (viewer/viewer.html), built into the tools: one HTML file
 * with its styles and script inside, which shows a replay or a tournament
 * (docs/competition.md). It needs no server and nothing from the network.
 */
#ifndef S2W_MATCH_VIEWER_H
#define S2W_MATCH_VIEWER_H

#include <stddef.h>

#include <vector>

typedef enum {
    S2W_VIEWER_EMPTY,      /* the viewer alone: it opens replay files dropped on it */
    S2W_VIEWER_REPLAY,     /* with a replay inside (JSON Lines) */
    S2W_VIEWER_TOURNAMENT, /* with a tournament inside (one JSON object) */
} S2wViewerData;

/*
 * The viewer page with `len` bytes of `data` inside. The data must not
 * contain '<' (script2win's JSON writer escapes it), so it cannot end the
 * <script> element that holds it. Returns 0, or -1 with `error` set.
 */
int s2w_viewer_page(S2wViewerData kind, const char *data, size_t len, std::vector<char> *out,
                    char *error, size_t error_size);

#endif
