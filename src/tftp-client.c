#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/shell/shell.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(tftp_client_tool, CONFIG_KERNEL_LOG_LEVEL);

#include <zephyr/net/tftp.h>
#include "tftp_client.h"

#include <zephyr/storage/disk_access.h>
#include <zephyr/fs/fs.h>
#include "flash_helper.h"

#define CACHE_BUF_ALIGNMENT COND_CODE_1(CONFIG_DCACHE, (CONFIG_DCACHE_LINE_SIZE), (4))

static struct tftpc g_client;
static uint8_t *g_buf;
static int32_t g_buf_index;
static uint32_t g_buf_index_total;
static uint32_t g_buf_checksum;
static uint32_t g_buf_old;
static uint32_t g_offset_inc;
static const struct device *g_flash_dev;
static uint32_t g_readback_checksum;
static uint32_t g_op;
static struct fs_file_t *g_file;
K_MUTEX_DEFINE(g_mutex);

enum tftp_op {
    TFTPC_NORMAL,
    TFTPC_GET_FLASHCP,
    TFTPC_GET_CP,
};

static void tftp_event_callback(const struct tftp_evt *evt)
{
    if ((!evt)) {
        __ASSERT_NO_MSG(0);
        // return -EINVAL;
    }

    switch (evt->type) {
    case TFTP_EVT_DATA:
        // LOG_HEXDUMP_INF(evt->param.data.data_ptr,
        //         evt->param.data.len,
        //         "Received data: ");
        if ((g_buf_index + evt->param.data.len) > CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE) {
            if (TFTPC_GET_FLASHCP == g_op) {
                for (uint32_t i = 0; i < g_buf_index; i++) {
                    g_buf_checksum += g_buf[i];
                }
                flash_program_helper(g_flash_dev, g_offset_inc, g_buf, g_buf_index);
                g_offset_inc += g_buf_index;
            } else if (TFTPC_GET_CP == g_op) {
                for (uint32_t i = 0; i < g_buf_index; i++) {
                    g_buf_checksum += g_buf[i];
                }
                int ret = fs_write(g_file, g_buf, g_buf_index);
                if (ret < 0) {
                    __ASSERT_NO_MSG(0);
                }
            } else {
                printf("file size[0x%08x] should be less than %#x\n",
                       g_buf_index + evt->param.data.len,
                       CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
                break;
            }
            g_buf_index = 0;
        }
        memcpy(g_buf + g_buf_index, evt->param.data.data_ptr, evt->param.data.len);
        g_buf_index += evt->param.data.len;
        g_buf_index_total += evt->param.data.len;
        if ((g_buf_index_total - g_buf_old) >= CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE) {
            printf("%u(KB)\n", g_buf_index_total >> 10);
            g_buf_old = g_buf_index_total;
        }
        break;
    case TFTP_EVT_ERROR:
        printf("Error code %d msg: %s\n", evt->param.error.code, evt->param.error.msg);
    default:
        break;
    }
}

static int cmd_tftp_get_flashcp(const struct shell *sh, size_t argc, char **argv)
{
    k_mutex_lock(&g_mutex, K_FOREVER);
    int ret;
    const char *file_name_str = argv[1];
    const char *flash_dev_name_str = argv[2];
    const char *flash_offset_str = argv[3];

    g_buf_index = 0;
    g_buf_checksum = 0;
    g_buf_old = 0;
    g_readback_checksum = 0;
    g_buf_index_total = 0;

    g_op = TFTPC_GET_FLASHCP;

    uint32_t offset = strtoul(flash_offset_str, NULL, 16);
    g_offset_inc = offset;
    g_flash_dev = device_get_binding(flash_dev_name_str);
    if (!g_flash_dev) {
        printf("flash device not found");
        goto error_exit;
    }

    g_buf = (uint8_t *)aligned_alloc(CACHE_BUF_ALIGNMENT, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
    if (NULL == g_buf) {
        printf("malloc fail");
        goto error_exit;
    }
    printf("TFTP client: flashcp %s %s %08x\n", file_name_str, flash_dev_name_str, g_offset_inc);

    /* Get file1.bin in octet mode */
    // ret = tftp_get(&g_client, "file1.bin", "octet");
    ret = tftp_get(&g_client, file_name_str, "octet");
    if (ret < 0) {
        printf("Error while getting file (%d)\n", ret);
        goto error_exit;
    }

    if (g_buf_index > 0) {
        for (uint32_t i = 0; i < g_buf_index; i++) {
            g_buf_checksum += g_buf[i];
        }
        ret = flash_program_helper(g_flash_dev, g_offset_inc, g_buf, g_buf_index);
        if (ret) {
            printf("ret: %d", ret);
            goto error_exit;
        }
    }

    printf("verify\n");
    flash_checksum_helper(g_flash_dev, offset, g_buf_index_total, g_buf, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE, &g_readback_checksum);

    printf("TFTP client get done\n");
    printf("TFTP client get done: buffer: %p\n", g_buf);

    printf("checksum(hex): %#x\n", g_buf_checksum);
    printf("checksum(dec): %u\n", g_buf_checksum);

    printf("total(B) in hex: %#x\n", g_buf_index_total);
    printf("total(B) in dec: %u\n", g_buf_index_total);
    printf("total(KB) in dec: %u\n", g_buf_index_total >> 10);
    printf("total(MB) in dec: %u\n", g_buf_index_total >> 20);

    if (g_buf_checksum != g_readback_checksum) {
        printf("expect sum: %#x == actual sum %#x. verify fail\n", g_buf_checksum, g_readback_checksum);
    } else {
        printf("expect sum: %#x == actual sum %#x. verify pass\n", g_buf_checksum, g_readback_checksum);
    }

error_exit:
    if (g_buf) {
        free(g_buf);
        g_buf = NULL;
    }
    k_mutex_unlock(&g_mutex);

    return 0;
}

static int cmd_tftp_get_cp(const struct shell *sh, size_t argc, char **argv)
{
    k_mutex_lock(&g_mutex, K_FOREVER);
    int ret;
    const char *file_name_str = argv[1];
    const char *dest_file_name_str = argv[2];
    struct fs_file_t file;

    g_file = &file;
    g_buf_index = 0;
    g_buf_checksum = 0;
    g_buf_old = 0;
    g_readback_checksum = 0;
    g_buf_index_total = 0;

    g_op = TFTPC_GET_CP;

    g_buf = (uint8_t *)aligned_alloc(CACHE_BUF_ALIGNMENT, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
    if (NULL == g_buf) {
        printf("malloc fail");
        goto error_exit;
    }

    fs_file_t_init(g_file);
    ret = fs_open(g_file, dest_file_name_str, FS_O_CREATE | FS_O_RDWR | FS_O_TRUNC);
    if (ret < 0) {
        printf("FAIL: open %s: %d\n", dest_file_name_str, ret);
        goto error_exit;
    }

    ret = fs_seek(g_file, 0, FS_SEEK_SET);
    if (ret < 0) {
        printf("FAIL: seek %s: %d\n", dest_file_name_str, ret);
        goto error_exit;
    }

    printf("TFTP client: cp %s %s\n", file_name_str, dest_file_name_str);

    /* Get file1.bin in octet mode */
    // ret = tftp_get(&g_client, "file1.bin", "octet");
    ret = tftp_get(&g_client, file_name_str, "octet");
    if (ret < 0) {
        printf("Error while getting file (%d)\n", ret);
        goto error_exit;
    }

    if (g_buf_index > 0) {
        for (uint32_t i = 0; i < g_buf_index; i++) {
            g_buf_checksum += g_buf[i];
        }
        ret = fs_write(g_file, g_buf, g_buf_index);
        if (ret < 0) {
            printf("FAIL: write %s: %d\n", dest_file_name_str, ret);
            goto error_exit;
        }
    }

    printf("verify\n");
    ret = fs_seek(g_file, 0, FS_SEEK_SET);
    if (ret < 0) {
        printf("FAIL: seek %s: %d\n", dest_file_name_str, ret);
        goto error_exit;
    }

    while (1) {
        ret = fs_read(g_file, g_buf, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
        if (ret < 0) {
            printf("FAIL: read %s: [rd:%d]\n", dest_file_name_str, ret);
            goto error_exit;
        } else if (ret == 0) {
            break;
        } else {
            for (uint32_t i = 0; i < ret; i++) {
                g_readback_checksum += g_buf[i];
            }
        }
    }

    printf("TFTP client get done\n");
    printf("TFTP client get done: buffer: %p\n", g_buf);

    printf("checksum(hex): %#x\n", g_buf_checksum);
    printf("checksum(dec): %u\n", g_buf_checksum);

    printf("total(B) in hex: %#x\n", g_buf_index_total);
    printf("total(B) in dec: %u\n", g_buf_index_total);
    printf("total(KB) in dec: %u\n", g_buf_index_total >> 10);
    printf("total(MB) in dec: %u\n", g_buf_index_total >> 20);

    if (g_buf_checksum != g_readback_checksum) {
        printf("expect sum: %#x == actual sum %#x. verify fail\n", g_buf_checksum, g_readback_checksum);
    } else {
        printf("expect sum: %#x == actual sum %#x. verify pass\n", g_buf_checksum, g_readback_checksum);
    }

error_exit:
    if (g_buf) {
        free(g_buf);
        g_buf = NULL;
    }
    fs_close(g_file);
    k_mutex_unlock(&g_mutex);

    return 0;
}

static int tftp_init(const char *hostname, const char *hostport)
{
    if ((!hostname) || (!hostport)) {
        return -EINVAL;
    }

    struct sockaddr remote_addr;
    struct addrinfo *res, hints = { 0 };
    int ret;

    /* Setup TFTP server address */
    hints.ai_socktype = SOCK_DGRAM;

    ret = getaddrinfo(hostname, hostport, &hints, &res);
    if (ret != 0) {
        printf("Unable to resolve address\n");
        /* DNS error codes don't align with normal errors */
        return -ENOENT;
    }

    memcpy(&remote_addr, res->ai_addr, sizeof(remote_addr));
    freeaddrinfo(res);

    /* Save sockaddr into TFTP client handler */
    memcpy(&g_client.server, &remote_addr, sizeof(g_client.server));
    /* Register TFTP client callback */
    g_client.callback = tftp_event_callback;

    k_mutex_init(&g_mutex);
    return 0;
}

static int cmd_tftp_init(const struct shell *sh, size_t argc, char **argv)
{
    const char *ip;
    const char *port;
    ip = argv[1];
    port = argv[2];
    g_op = TFTPC_NORMAL;

    int ret = tftp_init(ip, port);
    if (ret < 0) {
        printf("Unable to initialize TFTP client\n");
        return ret;
    }

    return 0;
}

static int cmd_tftp_get(const struct shell *sh,
                        size_t argc,
                        char **argv)
{
    k_mutex_lock(&g_mutex, K_FOREVER);
    int ret;

    g_buf_index = 0;
    g_buf_checksum = 0;
    g_buf_old = 0;

    g_op = TFTPC_NORMAL;

    g_buf = (uint8_t *)aligned_alloc(CACHE_BUF_ALIGNMENT, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
    if (NULL == g_buf) {
        printf("malloc fail");
        goto error_exit;
    }

    /* Get file1.bin in octet mode */
    // ret = tftp_get(&g_client, "file1.bin", "octet");
    ret = tftp_get(&g_client, argv[1], "octet");
    if (ret < 0) {
        printf("Error while getting file (%d)\n", ret);
        goto error_exit;
    }

    printf("TFTP client get done\n");
    printf("TFTP client get done: buffer: %p\n", g_buf);
    for (uint32_t i = 0; i < g_buf_index; i++) {
        g_buf_checksum += g_buf[i];
    }
    printf("checksum(hex): %#x\n", g_buf_checksum);
    printf("checksum(dec): %u\n", g_buf_checksum);
    printf("index(B) in hex: %#x\n", g_buf_index);
    printf("index(B) in dec: %u\n", g_buf_index);
    printf("index(KB): %u\n", g_buf_index >> 10);
    printf("index(MB): %u\n", g_buf_index >> 20);

error_exit:
    if (g_buf) {
        free(g_buf);
        g_buf = NULL;
    }
    k_mutex_unlock(&g_mutex);

    return 0;
}

static int cmd_tftp_sum(const struct shell *sh, size_t argc, char **argv)
{
    uint8_t *data;
    uint32_t size;
    uint32_t sum = 0;

    g_op = TFTPC_NORMAL;
    data = (uint8_t *)strtoul(argv[1], NULL, 16);
    size = strtoul(argv[2], NULL, 16);

    for (uint32_t i = 0; i < size; i++) {
        sum += data[i];
    }

    printf("sum(hex): %#x\n", sum);
    printf("sum(dec): %u\n", sum);

    return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_tftp_cmds,
                               SHELL_CMD_ARG(init,
                                             NULL,
                                             "tftp init $ip $port"
                                             "Usage: init 192.168.1.101 69",
                                             cmd_tftp_init,
                                             3,
                                             0),
                               SHELL_CMD_ARG(get,
                                             NULL,
                                             "tftp get file"
                                             "Usage: get <file>",
                                             cmd_tftp_get,
                                             2,
                                             0),
                               SHELL_CMD_ARG(get_flashcp,
                                             NULL,
                                             "tftp get file && write to flash"
                                             "Usage: get_flashcp <file> <device> <offset>",
                                             cmd_tftp_get_flashcp,
                                             4,
                                             0),
                               SHELL_CMD_ARG(get_cp,
                                             NULL,
                                             "tftp get file && write to filesystem"
                                             "Usage: get_cp <source file> <dest file>",
                                             cmd_tftp_get_cp,
                                             3,
                                             0),
                               //    SHELL_CMD_ARG(put_flashcp,
                               //                  NULL,
                               //                  "tftp put file && write to flash"
                               //                  "Usage: put_flashcp <file> <device> <offset> <size>",
                               //                  cmd_tftp_put_flashcp,
                               //                  5,
                               //                  0),
                               //    SHELL_CMD_ARG(put_cp,
                               //                  NULL,
                               //                  "tftp put file && write to filesystem"
                               //                  "Usage: put_cp <source file> <dest file>",
                               //                  cmd_tftp_put_cp,
                               //                  3,
                               //                  0),
                               SHELL_CMD_ARG(sum,
                                             NULL,
                                             "sum file"
                                             "Usage: sum <offset> <size>",
                                             cmd_tftp_sum,
                                             3,
                                             0),
                               SHELL_SUBCMD_SET_END /* Array terminated. */
);

SHELL_CMD_REGISTER(tftpc, &sub_tftp_cmds, "tftp client commands", NULL);
