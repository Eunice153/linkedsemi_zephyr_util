
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/shell/shell.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(flashcp, CONFIG_KERNEL_LOG_LEVEL);

#include <zephyr/fs/fs.h>
#include "flash_helper.h"

int flashcp(const char *flash_dev_name_str,
            const uint32_t offset,
            const char *file_name_str,
            uint8_t *buf,
            const uint32_t buf_size)
{
    int ret = 0;
    struct fs_file_t file;

    uint32_t buf_checksum = 0;
    uint32_t readback_checksum = 0;
    uint32_t buf_index_total = 0;

    uint32_t offset_inc = offset;
    const struct device *flash_dev = device_get_binding(flash_dev_name_str);
    if (!flash_dev) {
        printf("flash device not found");
        goto error_exit;
    }

    printf("flashcp %s %s %08x\n", file_name_str, flash_dev_name_str, offset_inc);

    /* get file info */
    struct fs_dirent file_info;
    ret = fs_stat(file_name_str, &file_info);
    if (ret >= 0) {
        printf("file '%s' size %zu\n", file_info.name, file_info.size);
    } else {
        printf("Failed to get file [%s] info: %d\n", file_name_str, ret);
        goto error_exit;
    }

    fs_file_t_init(&file);
    ret = fs_open(&file, file_name_str, FS_O_READ);
    if (ret < 0) {
        printf("FAIL: open %s: %d\n", file_name_str, ret);
        goto error_exit;
    }

    ret = fs_seek(&file, 0, FS_SEEK_SET);
    if (ret < 0) {
        printf("FAIL: seek %s: %d\n", file_name_str, ret);
        goto error_exit;
    }

    printf("erase\n");
    ret = flash_erase(flash_dev, offset_inc, ROUND_UP(file_info.size, KB(4)));
    if (ret) {
        printf("ret: %d", ret);
        goto error_exit;
    }

    while (1) {
        ret = fs_read(&file, buf, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
        if (ret < 0) {
            printf("FAIL: read %s: [rd:%d]", file_name_str, ret);
            goto error_exit;
        } else if (ret == 0) {
            break;
        }
        int size = ret;
        buf_index_total += size;

        for (uint32_t i = 0; i < size; i++) {
            buf_checksum += buf[i];
        }
        printf("write: %#8.8x: %#8.8x\n", offset_inc, size);
        ret = flash_write(flash_dev, offset_inc, buf, size);
        if (ret) {
            printf("ret: %d", ret);
            goto error_exit;
        }
        offset_inc += size;
    }

    printf("verify\n");
    flash_checksum_helper(flash_dev, offset, buf_index_total, buf, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE, &readback_checksum);

    printf("checksum(hex): %#x\n", buf_checksum);
    printf("checksum(dec): %u\n", buf_checksum);

    printf("total(B) in hex: %#x\n", buf_index_total);
    printf("total(B) in dec: %u\n", buf_index_total);
    printf("total(KB) in dec: %u\n", buf_index_total >> 10);
    printf("total(MB) in dec: %u\n", buf_index_total >> 20);

    if (buf_checksum != readback_checksum) {
        printf("expect sum: %#x == actual sum %#x. verify fail\n", buf_checksum, readback_checksum);
    } else {
        printf("expect sum: %#x == actual sum %#x. verify pass\n", buf_checksum, readback_checksum);
    }

error_exit:
    fs_close(&file);

    return ret;
}

static int cmd_flashcp(const struct shell *sh, size_t argc, char **argv)
{
    int ret = 0;
    const char *file_name_str = argv[1];
    const char *flash_dev_name_str = argv[2];
    const char *flash_offset_str = argv[3];

    uint32_t offset = strtoul(flash_offset_str, NULL, 16);
    uint8_t *buf = (uint8_t *)malloc(CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
    if (NULL == buf) {
        printf("malloc fail");
        return -ENOSPC;
    }
    ret = flashcp(flash_dev_name_str, offset, file_name_str, buf, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);

    free(buf);

    return ret;
}

SHELL_CMD_ARG_REGISTER(flashcp,
                       NULL,
                       "tftp get file && write to flash"
                       "Usage: flashcp <file> <device> <offset>",
                       cmd_flashcp,
                       4,
                       0);
