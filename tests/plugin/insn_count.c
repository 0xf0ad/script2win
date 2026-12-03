/*
 * QEMU TCG plugin: count executed guest instructions, independently of icount.
 *
 * The tests use it to cross-check the instruction counts the lockstep
 * controller reports. Usage: -plugin libinsn_count.so,out=/path/to/file
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

static struct qemu_plugin_scoreboard *board;
static qemu_plugin_u64 count;
static char *out_path;

/*
 * Runs once per translated block. Each instruction gets an inline counter
 * increment, so counting needs no callback while the guest runs.
 */
static void on_translate(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    for (size_t i = 0; i < qemu_plugin_tb_n_insns(tb); i++) {
        qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(
            qemu_plugin_tb_get_insn(tb, i), QEMU_PLUGIN_INLINE_ADD_U64, count, 1);
    }
}

/* Writes the total when QEMU exits normally. */
static void on_plugin_exit(qemu_plugin_id_t id, void *userdata)
{
    FILE *f = fopen(out_path, "w");

    if (f) {
        fprintf(f, "%" PRIu64 "\n", qemu_plugin_u64_sum(count));
        fclose(f);
    }
}

/* Entry point; requires out=PATH. */
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "out=", 4) == 0) {
            out_path = strdup(argv[i] + 4);
        }
    }
    if (!out_path) {
        return -1;
    }
    board = qemu_plugin_scoreboard_new(sizeof(uint64_t));
    count = qemu_plugin_scoreboard_u64(board);
    qemu_plugin_register_vcpu_tb_trans_cb(id, on_translate);
    qemu_plugin_register_atexit_cb(id, on_plugin_exit, NULL);
    return 0;
}
