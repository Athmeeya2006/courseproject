#include "client.h"

static bool find_scheduler(const struct config *cfg, struct sched_addr *addr) {
	printf("[Client] Looking for scheduler via UDP discovery (port %d)...\n", cfg->discovery_port);
	fflush(stdout);

	if (discovery_find(cfg->discovery_port, addr)) {
		printf("[Client] Scheduler found at %s:%d.\n", addr->host, addr->port);
		return true;
	}

	if (!cfg->fallback.set) {
		fprintf(stderr, "[Client] Error: no discovery reply and no fallback address given.\n");
		return false;
	}

	printf("[Client] No discovery reply, using fallback %s:%d.\n", cfg->fallback.host, cfg->fallback.port);
	*addr = cfg->fallback;
	return true;
}

int conn_open(const struct config *cfg) {
	struct sched_addr addr;

	if (!find_scheduler(cfg, &addr))
		return -1;

	int fd = net_connect(&addr);
	if (fd < 0) {
		fprintf(stderr, "[Client] Error: cannot connect to %s:%d: %s\n", addr.host, addr.port, strerror(errno));
		return -1;
	}

	printf("[Client] Connected to Scheduler.\n");
	return fd;
}

// after a dropped connection: find the scheduler again and log back in without asking for the name,
// waiting longer before each retry; returns the new socket, or -1 after the last retry
int conn_reconnect(const struct config *cfg) {
	long wait = RECONNECT_FIRST_WAIT_MS;

	for (int retry = 0; retry <= RECONNECT_RETRIES; retry++) {
		if (retry > 0) {
			printf("[Client] Could not reconnect, retrying in %ld ms (%d/%d)...\n", wait, retry, RECONNECT_RETRIES);
			sleep_ms(wait);
			wait *= 2;
		}

		int fd = conn_open(cfg);
		if (fd >= 0) {
			if (login_hello(fd, cfg->username)) {
				printf("Logged in as %s.\n", cfg->username);
				return fd;
			}
			close(fd);
		}
	}
	return -1;
}
