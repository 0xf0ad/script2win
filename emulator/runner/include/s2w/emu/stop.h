/*
 * Ending a tool early: Ctrl-C, `kill`, a closed terminal or a closed pipe
 * (s2w ... | head). Every emulator keeps a 4 MB flash image in $TMPDIR, which
 * only s2w_emu_close() deletes, so a tool with emulators running must not end
 * at once. It notes the signal instead, gives up after the round under way,
 * closes its emulators, and then ends by that same signal.
 */
#ifndef S2W_EMU_STOP_H
#define S2W_EMU_STOP_H

/*
 * From here on these signals are only noted; a second Ctrl-C still ends the
 * program at once. One that is ignored, as under nohup, stays ignored.
 */
void s2w_stop_catch(void);

/* True once a signal was noted; always false without s2w_stop_catch(). */
bool s2w_stop_asked(void);

/* Undoes s2w_stop_catch(), and ends the program if a signal was noted. */
void s2w_stop_release(void);

#endif
