#include <string.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/reboot.h>

static int cmd_reboot(const struct shell *sh, size_t argc, char **argv)
{
    if (2 == argc) {
        if (0 == memcmp(argv[1], "warm", 5)) {
            sys_reboot(SYS_REBOOT_WARM);
        } else if (0 == memcmp(argv[1], "cold", 5)) {
            sys_reboot(SYS_REBOOT_COLD);
        } 
    }
    sys_reboot(SYS_REBOOT_WARM);

    return 0;
}

SHELL_CMD_ARG_REGISTER(reboot, NULL, "reboot", cmd_reboot, 1, 1);
