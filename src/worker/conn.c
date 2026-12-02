#include "worker.h"

static bool find_scheduler(const struct config *cfg, struct sched_addr *addr) {
	log_line("Looking for scheduler via UDP discovery (port %d)...", cfg->discovery_port);

	if (discovery_find(cfg->discovery_port, addr)) {
		log_line("Scheduler found at %s:%d.", addr->host, addr->port);
		return true;
	}

	if (!cfg->fallback.set) {
		log_line("Error: no discovery reply and no fallback address given.");
		return false;
	}

	log_line("No discovery reply, using fallback %s:%d.", cfg->fallback.host, cfg->fallback.port);
	*addr = cfg->fallback;
	return true;
}

int conn_open(const struct config *cfg) {
	struct sched_addr addr;

	if (!find_scheduler(cfg, &addr))
		return -1;

	log_line("Connecting to scheduler at %s:%d...", addr.host, addr.port);
	int fd = net_connect(&addr);
	if (fd < 0) {
		log_line("Error: cannot connect to %s:%d: %s", addr.host, addr.port, strerror(errno));
		return -1;
	}
	return fd;
}

// sends our capacity and the programs in our cache; on success the log tag carries the ID the scheduler gave us
bool conn_register(int fd, const struct config *cfg) {
	struct buf b;

	buf_init(&b);
	buf_put_u32(&b, (uint32_t)cfg->cores);
	buf_put_u32(&b, (uint32_t)cfg->ram_mb);
	buf_put_u32(&b, (uint32_t)cfg->gpus);
	// read from the folder each time, so after a restart or reconnect the scheduler learns what's still there
	cache_put_hashes(&b);
	int rc = buf_send(fd, MSG_REGISTER, &b);
	buf_free(&b);
	if (rc < 0)
		return false;

	uint32_t type;
	uint8_t *payload;
	size_t len;
	if (proto_recv(fd, &type, &payload, &len) < 0)
		return false;

	struct reader r;
	reader_init(&r, payload, len);
	uint32_t id = reader_u32(&r);
	bool ok = type == MSG_REGISTER_OK && !r.failed && id <= INT_MAX;
	free(payload);
	if (!ok)
		return false;

	log_set_tag("WORKER %u", id);
	log_line("Registered successfully. ID: %u. Capacity: %d Cores, %dMB RAM, %d GPU.", id, cfg->cores, cfg->ram_mb, cfg->gpus);
	log_line("Heartbeat active. Waiting for jobs...");
	return true;
}

// after a lost connection: find the scheduler again and register as a new worker,
// waiting longer before each retry; returns the new socket, or -1 after the last retry
int conn_reconnect(const struct config *cfg) {
	long wait = RECONNECT_FIRST_WAIT_MS;

	// the spec logs without an ID until we are registered again
	log_set_tag("WORKER");
	for (int retry = 0; retry <= RECONNECT_RETRIES; retry++) {
		if (retry > 0) {
			log_line("Could not reach the scheduler, retrying in %ld ms (%d/%d)...", wait, retry, RECONNECT_RETRIES);
			sleep_ms(wait);
			wait *= 2;
		}

		int fd = conn_open(cfg);
		if (fd >= 0) {
			if (conn_register(fd, cfg))
				return fd;
			close(fd);
		}
	}
	return -1;
}
