#include <stdio.h>
#include <zephyr/drivers/flash.h>
#include "flash_helper.h"

int flash_program_helper(const struct device *const flash_dev,
                                uint32_t offset,
                                uint8_t *buf,
                                uint32_t size)
{
    if ((!flash_dev) || (!buf)) {
        return -EINVAL;
    }

    int ret;

    printf("flash offset: 0x%08x\n", offset);
    printf("erase\n");
    ret = flash_erase(flash_dev, offset, ROUND_UP(size, KB(4)));
    if (ret) {
        printf("ret: %d", ret);
        return ret;
    }

    printf("write\n");
    ret = flash_write(flash_dev, offset, buf, size);
    if (ret) {
        printf("ret: %d", ret);
        return ret;
    }

    return 0;
}

int flash_checksum_helper(const struct device *const flash_dev,
                                 const uint32_t offset,
                                 int32_t size,
                                 uint8_t *buf,
                                 const uint32_t buf_size,
                                 uint32_t *sum)
{
    if ((!flash_dev) || (!buf) || (!sum)) {
        return -EINVAL;
    }

    int32_t step = buf_size;
    int32_t remain_dec = size;
    uint32_t offset_inc = offset;

    printf("flash offset: 0x%08x\n", offset);
    *sum = 0;
    while ((int32_t)(remain_dec - step) > 0) {
        /* destory buffer */
        buf[0] += sizeof(buf[0]);
        int ret = flash_read(flash_dev, offset_inc, buf, step);
        if (ret) {
            printf("ret: %d", ret);
            return ret;
        }
        for (uint32_t i = 0; i < step; i++) {
            *sum += buf[i];
        }
        remain_dec -= step;
        offset_inc += step;
    }
    if (remain_dec > 0) {
        /* destory buffer */
        buf[0] += sizeof(buf[0]);
        int ret = flash_read(flash_dev, offset_inc, buf, remain_dec);
        if (ret) {
            printf("ret: %d", ret);
            return ret;
        }
        for (uint32_t i = 0; i < remain_dec; i++) {
            *sum += buf[i];
        }
        remain_dec = 0;
    }

    return 0;
}
