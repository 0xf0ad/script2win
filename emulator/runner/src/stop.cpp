/* Notes the signals that end a tool, so that it can clean up first (stop.h). */
#include "s2w/emu/stop.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static const int signals[] = {SIGINT, SIGTERM, SIGHUP, SIGPIPE};
#define SIGNALS (sizeof signals / sizeof signals[0])

static volatile sig_atomic_t noted; /* the first signal that came, or 0 */

/* The signal handler. */
static void note(int number) {
    if (noted == 0)
        noted = number;
}

void s2w_stop_catch(void) {
    struct sigaction act;

    memset(&act, 0, sizeof act);
    sigemptyset(&act.sa_mask);
    act.sa_handler = note;
    for (size_t i = 0; i < SIGNALS; i++) {
        struct sigaction old;

        /* SIGPIPE comes again with every write to the closed pipe, so it stays caught. */
        act.sa_flags = SA_RESTART | (signals[i] == SIGPIPE ? 0 : (int)SA_RESETHAND);
        if (sigaction(signals[i], NULL, &old) == 0 && old.sa_handler != SIG_IGN)
            sigaction(signals[i], &act, NULL);
    }
}

bool s2w_stop_asked(void) {
    return noted != 0;
}

void s2w_stop_release(void) {
    if (noted != 0)
        fflush(NULL); /* the signal would throw away what is still to be printed */
    for (size_t i = 0; i < SIGNALS; i++) {
        struct sigaction old;

        if (sigaction(signals[i], NULL, &old) == 0 && old.sa_handler == note)
            signal(signals[i], SIG_DFL);
    }
    if (noted != 0)
        raise(noted);
}
