int flash_program_helper(const struct device *const flash_dev,
                                uint32_t offset,
                                uint8_t *buf,
                                uint32_t size);

int flash_checksum_helper(const struct device *const flash_dev,
                                 const uint32_t offset,
                                 int32_t size,
                                 uint8_t *buf,
                                 const uint32_t buf_size,
                                 uint32_t *sum);
