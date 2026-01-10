#if 0
#include <zephyr/net/tftp.h>
#include "tftp_client.h"

#define ADDRLEN(sa) \
	(sa.sa_family == AF_INET ? \
		sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6))

/*
 * Prepare a request as required by RFC1350. This packet can be sent
 * out directly to the TFTP server.
 */
static size_t make_request(uint8_t *buf, int request,
			   const char *remote_file, const char *mode)
{
	char *ptr = (char *)buf;
	const char def_mode[] = "octet";

	/* Fill in the Request Type. */
	sys_put_be16(request, ptr);
	ptr += 2;

	/* Copy the name of the remote file. */
	strncpy(ptr, remote_file, TFTP_MAX_FILENAME_SIZE);
	ptr += strlen(remote_file);
	*ptr++ = '\0';

	/* Default to "Octet" if mode not specified. */
	if (mode == NULL) {
		mode = def_mode;
	}

	/* Copy the mode of operation. */
	strncpy(ptr, mode, TFTP_MAX_MODE_SIZE);
	ptr += strlen(mode);
	*ptr++ = '\0';

	return ptr - (char *)buf;
}

/*
 * Send Data message to the TFTP Server and receive ACK message from it.
 */
static int send_data(int sock, struct tftpc *client, uint32_t block_no, const uint8_t *data_buffer,
		     size_t data_size)
{
	int ret;
	int send_count = 0, ack_count = 0;
	struct zsock_pollfd fds = {
		.fd     = sock,
		.events = ZSOCK_POLLIN,
	};

	LOG_DBG("Client send data: block no %u, size %u", block_no, data_size + TFTP_HEADER_SIZE);

	do {
		if (send_count > TFTP_REQ_RETX) {
			LOG_ERR("No more retransmits. Exiting");
			return TFTPC_RETRIES_EXHAUSTED;
		}

		/* Prepare DATA packet, send it out then poll for ACK response */
		sys_put_be16(DATA_OPCODE, client->tftp_buf);
		sys_put_be16(block_no, client->tftp_buf + 2);
		memcpy(client->tftp_buf + TFTP_HEADER_SIZE, data_buffer, data_size);

		ret = zsock_send(sock, client->tftp_buf, data_size + TFTP_HEADER_SIZE, 0);
		if (ret < 0) {
			LOG_ERR("send() error: %d", -errno);
			return -errno;
		}

		do {
			if (ack_count > TFTP_REQ_RETX) {
				LOG_WRN("No more waiting for ACK");
				break;
			}

			ret = zsock_poll(&fds, 1, CONFIG_TFTPC_REQUEST_TIMEOUT);
			if (ret < 0) {
				LOG_ERR("recv() error: %d", -errno);
				return -errno;  /* IO error */
			} else if (ret == 0) {
				break;		/* no response, re-send data */
			}

			ret = zsock_recv(sock, client->tftp_buf, TFTPC_MAX_BUF_SIZE, 0);
			if (ret < 0) {
				LOG_ERR("recv() error: %d", -errno);
				return -errno;
			}

			if (ret != TFTP_HEADER_SIZE) {
				break; /* wrong response, re-send data */
			}

			uint16_t opcode = sys_get_be16(client->tftp_buf);
			uint16_t blockno = sys_get_be16(client->tftp_buf + 2);

			LOG_DBG("Receive: opcode %u, block no %u, size %d",
				opcode, blockno, ret);

			if (opcode == ACK_OPCODE && blockno == block_no) {
				return TFTPC_SUCCESS;
			} else if (opcode == ACK_OPCODE && blockno < block_no) {
				LOG_WRN("Server responded with obsolete block number.");
				ack_count++;
				continue; /* duplicated ACK */
			} else if (opcode == ERROR_OPCODE) {
				if (client->callback) {
					struct tftp_evt evt = {
						.type = TFTP_EVT_ERROR
					};

					evt.param.error.msg = client->tftp_buf + TFTP_HEADER_SIZE;
					evt.param.error.code = block_no;
					client->callback(&evt);
				}
				LOG_WRN("Server responded with obsolete block number.");
				break;
			} else {
				LOG_ERR("Server responded with invalid opcode or block number.");
				break; /* wrong response, re-send data */
			}
		} while (true);

		send_count++;
	} while (true);

	return TFTPC_REMOTE_ERROR;
}

static int send_request(int sock, struct tftpc *client,
			int request, const char *remote_file, const char *mode)
{
	int tx_count = 0;
	size_t req_size;
	int ret;

	/* Create TFTP Request. */
	req_size = make_request(client->tftp_buf, request, remote_file, mode);

	do {
		tx_count++;

		LOG_DBG("Sending TFTP request %d file %s", request,
			remote_file);

		/* Send the request to the server */
		ret = zsock_sendto(sock, client->tftp_buf, req_size, 0, &client->server,
				   ADDRLEN(client->server));
		if (ret < 0) {
			break;
		}

		/* Poll for the response */
		struct zsock_pollfd fds = {
			.fd     = sock,
			.events = ZSOCK_POLLIN,
		};

		ret = zsock_poll(&fds, 1, CONFIG_TFTPC_REQUEST_TIMEOUT);
		if (ret <= 0) {
			LOG_DBG("Failed to get data from the TFTP Server"
				", req. no. %d", tx_count);
			continue;
		}

		/* Receive data from the TFTP Server. */
		struct sockaddr from_addr;
		socklen_t from_addr_len = sizeof(from_addr);

		ret = zsock_recvfrom(sock, client->tftp_buf, TFTPC_MAX_BUF_SIZE, 0,
				     &from_addr, &from_addr_len);
		if (ret < TFTP_HEADER_SIZE) {
			req_size = make_request(client->tftp_buf, request,
						remote_file, mode);
			continue;
		}

		/* Limit communication to the specific address:port */
		if (zsock_connect(sock, &from_addr, from_addr_len) < 0) {
			ret = -errno;
			LOG_ERR("connect failed, err %d", ret);
			break;
		}

		break;

	} while (tx_count <= TFTP_REQ_RETX);

	return ret;
}

int tftp_put_flashcp(struct tftpc *client, const char *remote_file, const char *mode,
		const uint8_t *user_buf, uint32_t user_buf_size,
		const struct device *const flash_dev, uint32_t flash_offset, uint32_t flash_read_size)
{
	int sock;
	uint32_t tftpc_block_no = 1;
	uint32_t tftpc_index = 0;
	uint32_t tftpc_index_total_old = 0;
	uint32_t tftpc_index_total = 0;
	uint32_t send_size;
	uint8_t *send_buffer;
	int ret;

	if (client == NULL || user_buf == NULL || user_buf_size == 0) {
		return -EINVAL;
	}

	sock = zsock_socket(client->server.sa_family, SOCK_DGRAM, IPPROTO_UDP);
	if (sock < 0) {
		LOG_ERR("Failed to create UDP socket: %d", errno);
		return -errno;
	}

	/* Send out the WRITE request to the TFTP Server. */
	ret = send_request(sock, client, WRITE_REQUEST, remote_file, mode);

	/* Check connection initiation result */
	if (ret >= TFTP_HEADER_SIZE) {
		uint16_t opcode = sys_get_be16(client->tftp_buf);
		uint16_t block_no = sys_get_be16(client->tftp_buf + 2);

		LOG_DBG("Receive: opcode %u, block no %u, size %d", opcode, block_no, ret);

		if (opcode == ERROR_OPCODE) {
			if (client->callback) {
				struct tftp_evt evt = {
					.type = TFTP_EVT_ERROR
				};

				evt.param.error.msg = client->tftp_buf + TFTP_HEADER_SIZE;
				evt.param.error.code = block_no;
				client->callback(&evt);
			}
			LOG_ERR("Server responded with service reject.");
			ret = TFTPC_REMOTE_ERROR;
			goto put_end;
		} else if (opcode != ACK_OPCODE || block_no != 0) {
			LOG_ERR("Server responded with invalid opcode or block number.");
			ret = TFTPC_REMOTE_ERROR;
			goto put_end;
		}
	} else {
		ret = TFTPC_REMOTE_ERROR;
		goto put_end;
	}

	/* Send out data by chunks */
	do {
		send_size = user_buf_size - tftpc_index;
		if (send_size > TFTP_BLOCK_SIZE) {
			send_size = TFTP_BLOCK_SIZE;
		} else {
			int read_offset = flash_offset + tftpc_index_total;
			int remain_size = flash_read_size - tftpc_index_total;
			int read_size = remain_size > user_buf_size ? user_buf_size : remain_size;
			if (read_size > 0) {
				flash_read(flash_dev, read_offset, (void *)user_buf, read_size);
				send_size += read_size;
				if (send_size > TFTP_BLOCK_SIZE) {
					send_size = TFTP_BLOCK_SIZE;
				}
			}
		}
		send_buffer = (uint8_t *)(user_buf + tftpc_index);

		ret = send_data(sock, client, tftpc_block_no, send_buffer, send_size);
		if (ret != TFTPC_SUCCESS) {
			goto put_end;
		} else {
			tftpc_index += send_size;
			tftpc_index_total += send_size;
			if ((tftpc_index_total - tftpc_index_total_old) >= MB(1)) {
				shell_print(g_shell_ctx, "%u(KB)", tftpc_index_total >> 10);
				tftpc_index_total_old = tftpc_index_total;
			}
			tftpc_block_no++;
		}

		/* Per RFC1350, the end of a transfer is marked
		 * by datagram size < TFTPC_MAX_BUF_SIZE.
		 */
		if (send_size < TFTP_BLOCK_SIZE) {
			LOG_DBG("%d bytes sent.", tftpc_index);
			ret = tftpc_index;
			break;
		}

	} while (true);

put_end:
	zsock_close(sock);
	return ret;
}

static int cmd_tftp_put_flashcp(const struct shell *shell_ctx,
			size_t argc, char **argv)
{
	int ret;
	const char *flash_dev_name_str = argv[1];
	const char *flash_offset_str = argv[2];
	const char *file_size = argv[3];
	const char *file_name_str = argv[4];

	data_arr_index = 0;
	data_arr_checksum = 0;
	data_arr_old = 0;
	readback_checksum = 0;
	data_arr_index_total = 0;

	// g_op = TFTPC_GET_FLASHCP;
	g_shell_ctx = shell_ctx;

	uint32_t offset = strtoul(flash_offset_str, NULL, 16);
	uint32_t size = strtoul(file_size, NULL, 16);
	// g_offset_inc = offset;
	g_flash_dev = device_get_binding(flash_dev_name_str);
	if (!g_flash_dev) {
		shell_error(shell_ctx, "flash device not found");
		return -ENODEV;
	}

	data_arr = (uint8_t *)malloc(CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
	if (NULL == data_arr) {
		shell_error(shell_ctx, "no ram");
		return -ENOSPC;
	}
	shell_print(shell_ctx, "TFTP client: flashcp %s %08x %08x %s", flash_dev_name_str, offset, size, file_name_str);
	
	int read_size = size > CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE ? CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE : size;
	ret = flash_read(g_flash_dev, offset, (void *)data_arr, read_size);
	__ASSERT_NO_MSG(0 == ret);
	/* Get file1.bin in octet mode */
	// ret = tftp_put(&client, "file1.bin", "octet");
	ret = tftp_put_flashcp(&client, file_name_str, "octet",
			data_arr, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE,
			g_flash_dev, offset, size);
	if (ret < 0) {
		shell_print(shell_ctx, "Error while putting file (%d)", ret);
		free(data_arr);
		return ret;
	}

	shell_print(shell_ctx, "TFTP client put done");
	shell_print(shell_ctx, "TFTP client put done: buffer: %p", data_arr);
	// shell_print(shell_ctx, "TFTP client put done: time: %llu.%llu(s)", milliseconds_spent / 1000, milliseconds_spent % 1000);

	free(data_arr);

	return 0;
}

static int cmd_tftp_put_cp(const struct shell *shell_ctx,
			size_t argc, char **argv)
{
	// int ret;
	// const char *file_name_str = argv[1];
	// const char *dest_file_name_str = argv[2];
	// struct fs_file_t file;

	// g_file = &file;
	// data_arr_index = 0;
	// data_arr_checksum = 0;
	// data_arr_old = 0;
	// readback_checksum = 0;
	// data_arr_index_total = 0;
	// milliseconds_spent_earse = 0;
	// milliseconds_spent_write = 0;
	// milliseconds_spent_verify = 0;

	// g_op = TFTPC_GET_CP;
	// g_shell_ctx = shell_ctx;

	// fs_file_t_init(g_file);
	// ret = fs_open(g_file, dest_file_name_str, FS_O_CREATE | FS_O_RDWR | FS_O_TRUNC);
	// if (ret < 0) {
	// 	shell_print(shell_ctx, "FAIL: open %s: %d", dest_file_name_str, ret);
	// 	return ret;
	// }

	// // ret = fs_truncate(g_file, 0);
	// // if (ret) {
	// // 	shell_print(shell_ctx, "fs_truncate failed [%d]\n", ret);
	// // 	fs_close(g_file);
	// // 	__ASSERT_NO_MSG(0);
	// // }

	// ret = fs_seek(g_file, 0, FS_SEEK_SET);
	// if (ret < 0) {
	// 	shell_print(shell_ctx, "FAIL: seek %s: %d", dest_file_name_str, ret);
	// 	__ASSERT_NO_MSG(0);
	// }

	// data_arr = (uint8_t *)malloc(CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
	// if (NULL == data_arr) {
	// 	shell_error(shell_ctx, "no ram");
	// 	return -ENOSPC;
	// }
	// shell_print(shell_ctx, "TFTP client: cp %s %s", file_name_str, dest_file_name_str);

	// /* Get file1.bin in octet mode */
	// // ret = tftp_put(&client, "file1.bin", "octet");
	// ret = tftp_put(&client, file_name_str, "octet");
	// if (ret < 0) {
	// 	shell_print(shell_ctx, "Error while putting file (%d)", ret);
	// 	free(data_arr);
	// 	return ret;
	// }

	// if (data_arr_index > 0) {
	// 	for (uint32_t i = 0; i < data_arr_index; i++) {
	// 		data_arr_checksum += data_arr[i];
	// 	}
	//  	ret = fs_write(g_file, data_arr, data_arr_index);
	//  	if (ret < 0) {
	//  		shell_print(shell_ctx, "FAIL: write %s: %d", dest_file_name_str, ret);
	//  		__ASSERT_NO_MSG(0);
	//  	}
	// }

	// shell_print(shell_ctx, "verify");
	
	// ret = fs_seek(g_file, 0, FS_SEEK_SET);
	// if (ret < 0) {
	// 	shell_print(shell_ctx, "FAIL: seek %s: %d", dest_file_name_str, ret);
	// 	__ASSERT_NO_MSG(0);
	// }
	
	// while(1) {
	// 	data_arr[0] += sizeof(data_arr[0]);
	// 	ret = fs_read(g_file, data_arr, CONFIG_LINKEDSEMI_ZEPHYR_UTIL_LARGE_BUFFER_SIZE);
	// 	if (ret < 0) {
	// 		shell_print(shell_ctx, "FAIL: read %s: [rd:%d]", dest_file_name_str, ret);
	// 		__ASSERT_NO_MSG(0);
	// 	} else if (ret == 0) {
	// 		break;
	// 	} else {
	// 		for (uint32_t i = 0; i < ret; i++) {
	// 			readback_checksum += data_arr[i];
	// 		}
	// 	}
	// }

	// shell_print(shell_ctx, "TFTP client put done");
	// shell_print(shell_ctx, "TFTP client put done: buffer: %p", data_arr);
	// // shell_print(shell_ctx, "TFTP client put done: time: %llu.%llu(s)", milliseconds_spent / 1000, milliseconds_spent % 1000);

	// shell_print(shell_ctx, "data_arr_checksum(hex): %#x", data_arr_checksum);
	// shell_print(shell_ctx, "data_arr_checksum(dec): %u", data_arr_checksum);

	// shell_print(shell_ctx, "data_arr_index_total(B) in hex: %#x", data_arr_index_total);
	// shell_print(shell_ctx, "data_arr_index_total(B) in dec: %u", data_arr_index_total);
	// shell_print(shell_ctx, "data_arr_index_total(KB) in dec: %u", data_arr_index_total >> 10);
	// shell_print(shell_ctx, "data_arr_index_total(MB) in dec: %u", data_arr_index_total >> 20);

	// if (data_arr_checksum != readback_checksum) {
	// 	shell_print(shell_ctx, "expect sum: %#x == actual sum %#x. verify fail", data_arr_checksum, readback_checksum);
	// } else {
	// 	shell_print(shell_ctx, "expect sum: %#x == actual sum %#x. verify pass", data_arr_checksum, readback_checksum);
	// }

	// fs_close(g_file);
	// free(data_arr);

	return 0;
}
#endif
