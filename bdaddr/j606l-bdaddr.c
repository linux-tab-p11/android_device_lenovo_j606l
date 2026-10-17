// SPDX-License-Identifier: Apache-2.0
/*
 * j606l-bdaddr: set the public address of hci0 through the Bluetooth
 * management interface (MGMT_OP_SET_PUBLIC_ADDRESS).
 *
 * The WCN3990 has no address of its own: without one the kernel keeps hci0
 * "unconfigured" and the Bluetooth HAL waits for it forever. The factory
 * address is in the persist partition, read by set_bdaddr.sh.
 *
 * Usage: j606l-bdaddr XX:XX:XX:XX:XX:XX
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define BTPROTO_HCI		1
#define HCI_DEV_NONE		0xffff
#define HCI_CHANNEL_CONTROL	3

#define MGMT_OP_SET_PUBLIC_ADDRESS	0x0039
#define MGMT_EV_CMD_COMPLETE		0x0001
#define MGMT_EV_CMD_STATUS		0x0002

struct sockaddr_hci {
	sa_family_t hci_family;
	uint16_t hci_dev;
	uint16_t hci_channel;
};

struct mgmt_hdr {
	uint16_t opcode;
	uint16_t index;
	uint16_t len;
} __attribute__((packed));

int main(int argc, char **argv)
{
	struct sockaddr_hci addr = {
		.hci_family = AF_BLUETOOTH,
		.hci_dev = HCI_DEV_NONE,
		.hci_channel = HCI_CHANNEL_CONTROL,
	};
	struct timeval tv = { .tv_sec = 5 };
	uint8_t buf[sizeof(struct mgmt_hdr) + 64];
	struct mgmt_hdr *hdr = (struct mgmt_hdr *)buf;
	unsigned int b[6];
	int fd, i;

	if (argc != 2 || sscanf(argv[1], "%2x:%2x:%2x:%2x:%2x:%2x",
				&b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
		fprintf(stderr, "usage: %s XX:XX:XX:XX:XX:XX\n", argv[0]);
		return 2;
	}

	fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
	if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		perror("mgmt socket");
		return 1;
	}
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	/* Command for controller 0, the address in little-endian order */
	hdr->opcode = MGMT_OP_SET_PUBLIC_ADDRESS;
	hdr->index = 0;
	hdr->len = 6;
	for (i = 0; i < 6; i++)
		buf[sizeof(*hdr) + i] = b[5 - i];
	if (write(fd, buf, sizeof(*hdr) + 6) < 0) {
		perror("write");
		return 1;
	}

	/* Wait for the reply to our command; other events are skipped */
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		uint16_t op;

		if (n < 0) {
			perror("read");
			return 1;
		}
		if (n < (ssize_t)sizeof(*hdr) + 3)
			continue;
		if (hdr->opcode != MGMT_EV_CMD_COMPLETE && hdr->opcode != MGMT_EV_CMD_STATUS)
			continue;
		op = buf[sizeof(*hdr)] | buf[sizeof(*hdr) + 1] << 8;
		if (op != MGMT_OP_SET_PUBLIC_ADDRESS)
			continue;
		if (buf[sizeof(*hdr) + 2]) {
			fprintf(stderr, "set public address: status 0x%02x\n", buf[sizeof(*hdr) + 2]);
			return 1;
		}
		return 0;
	}
}
