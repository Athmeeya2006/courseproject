#include "common.h"

static bool read_reply(int fd, struct sched_addr *out) {
	char msg[64];
	struct sockaddr_in from;
	socklen_t from_len = sizeof(from);

	ssize_t n = recvfrom(fd, msg, sizeof(msg) - 1, 0, (struct sockaddr *)&from, &from_len);
	if (n < 0)
		return false;
	msg[n] = '\0';

	size_t prefix_len = strlen(DISCOVERY_REPLY_PREFIX);
	if (strncmp(msg, DISCOVERY_REPLY_PREFIX, prefix_len) != 0)
		return false;
	if (!parse_port(msg + prefix_len, &out->port))
		return false;

	// the reply only carries the port; the IP is whoever sent it
	if (inet_ntop(AF_INET, &from.sin_addr, out->host, sizeof(out->host)) == NULL)
		return false;

	out->set = true;
	return true;
}

bool discovery_find(int udp_port, struct sched_addr *out) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return false;

	int one = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) < 0) {
		close(fd);
		return false;
	}

	struct sockaddr_in to;
	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	to.sin_port = htons((uint16_t)udp_port);

	for (int attempt = 0; attempt < DISCOVERY_RETRIES; attempt++) {
		// a failed send (e.g. no network) still waits out the attempt
		sendto(fd, DISCOVERY_REQUEST, strlen(DISCOVERY_REQUEST), 0, (struct sockaddr *)&to, sizeof(to));

		long deadline = now_ms() + DISCOVERY_TIMEOUT_MS;
		long left = DISCOVERY_TIMEOUT_MS;

		while (left > 0) {
			struct pollfd pfd;
			pfd.fd = fd;
			pfd.events = POLLIN;
			pfd.revents = 0;

			int ready = poll(&pfd, 1, (int)left);
			if (ready > 0 && read_reply(fd, out)) {
				close(fd);
				return true;
			}
			left = deadline - now_ms();
		}
	}

	close(fd);
	return false;
}
