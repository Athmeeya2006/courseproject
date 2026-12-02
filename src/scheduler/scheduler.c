#include "scheduler.h"

int main(int argc, char *argv[]) {
	struct config cfg;

	if (!config_parse(argc, argv, &cfg)) {
		config_usage(argv[0]);
		return 1;
	}

	// a peer closing its socket must give us EPIPE, not kill the scheduler
	signal(SIGPIPE, SIG_IGN);
	log_set_tag("SCHEDULER");

	int listen_fd = server_listen(cfg.port);
	if (listen_fd < 0) {
		log_line("Error: cannot listen on TCP port %d: %s", cfg.port, strerror(errno));
		return 1;
	}
	log_line("Started on port %d. Algorithm: %s", cfg.port, sched_algorithm_name(cfg.algorithm));

	int disc_fd = responder_open(cfg.discovery_port);
	if (disc_fd < 0) {
		log_line("Error: cannot open discovery responder on UDP port %d: %s", cfg.discovery_port, strerror(errno));
		close(listen_fd);
		return 1;
	}
	log_line("Discovery responder listening on UDP port %d.", cfg.discovery_port);
	log_line("Listening for incoming connections...");

	for (;;) {
		transfer_pump();
		hasher_start();

		struct pollfd pfds[2 + MAX_CONNECTIONS + HASHERS_MAX];
		struct conn *owner[2 + MAX_CONNECTIONS] = {0};
		int n = 2;

		memset(pfds, 0, sizeof(pfds));
		pfds[0].fd = listen_fd;
		pfds[0].events = POLLIN;
		pfds[1].fd = disc_fd;
		pfds[1].events = POLLIN;
		for (int i = 0; i < MAX_CONNECTIONS; i++) {
			if (conns[i].used) {
				pfds[n].fd = conns[i].fd;
				pfds[n].events = POLLIN;
				if (conns[i].out.len > 0)
					pfds[n].events = POLLIN | POLLOUT;
				owner[n] = &conns[i];
				n++;
			}
		}
		int first_hasher = n;
		n += hasher_pollfds(&pfds[n]);

		if (poll(pfds, (nfds_t)n, schedule_timeout_ms()) < 0) {
			if (errno == EINTR)
				continue;
			log_line("Error: poll failed: %s", strerror(errno));
			break;
		}

		if (pfds[0].revents & POLLIN)
			conn_accept(listen_fd);
		if (pfds[1].revents & POLLIN)
			responder_handle(disc_fd, cfg.port);
		for (int k = 2; k < first_hasher; k++) {
			struct conn *c = owner[k];

			// handling an earlier connection can close this one (e.g. its send queue overflowed)
			if (c->used && (pfds[k].revents & POLLOUT))
				conn_write(c);
			if (c->used && (pfds[k].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
				conn_read(c);
		}
		hasher_read(&pfds[first_hasher], n - first_hasher);

		// before the pass, so jobs rescued from a DEAD worker are started again right away
		workers_check_heartbeats();
		crons_tick();
		schedule_run_if_due(cfg.algorithm);
	}

	close(disc_fd);
	close(listen_fd);
	return 1;
}
