#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/shell/shell.h>

#include "flash_helper.h"

int flashchecksum(const char *flash_dev_name_str,
                  uint32_t offset,
                  uint32_t size,
                  uint8_t *buf,
                  const uint32_t buf_size,
                  uint32_t *sum)
{
    __ASSERT_NO_MSG(flash_dev_name_str);
    __ASSERT_NO_MSG(sum);
    const struct device *flash_dev = NULL;
    uint8_t id[3] = {};
    int ret = 0;

    flash_dev = device_get_binding(flash_dev_name_str);
    __ASSERT_NO_MSG(flash_dev);

    ret = flash_read_jedec_id(flash_dev, id);
    if (ret == 0) {
        printf("jedec-id = [%02x %02x %02x];\n", id[0], id[1], id[2]);
    } else {
        printf("JEDEC ID read failed: %d\n", ret);
    }

    flash_checksum_helper(flash_dev, offset, size, buf, buf_size, sum);

    printf("sum(hex): %#x\n", *sum);
    printf("sum(dec): %u\n", *sum);

    return 0;
}

static int cmd_flashchecksum(const struct shell *sh, size_t argc, char **argv)
{
    uint32_t offset;
    uint32_t sum = 0;
    int32_t size = 0;
    const char *flash_dev_name_str = NULL;
    int ret = 0;

    if (argc > 3) {
        flash_dev_name_str = argv[1];
        offset = strtoul(argv[2], NULL, 16);
        size = strtoul(argv[3], NULL, 16);
    } else {
        return -EINVAL;
    }

    uint8_t *buf = (uint8_t *)malloc(CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
    if (NULL == buf) {
        printf("malloc fail");
        return -ENOSPC;
    }

    ret = flashchecksum(flash_dev_name_str, offset, size, buf, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE, &sum);

    free(buf);

    return ret;
}

SHELL_CMD_ARG_REGISTER(flashchecksum,
                       NULL,
                       "check flash"
                       "Usage: flashchecksum <device> <offset> <size>",
                       cmd_flashchecksum,
                       4,
                       0);
