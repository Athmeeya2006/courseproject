#include "worker.h"

int main(int argc, char *argv[]) {
	struct config cfg;

	if (!config_parse(argc, argv, &cfg)) {
		config_usage(argv[0]);
		return 1;
	}

	// no ID until the scheduler registers us
	log_set_tag("WORKER");
	config_clamp(&cfg);

	// a closed scheduler socket must give us EPIPE, not kill the worker
	signal(SIGPIPE, SIG_IGN);

	int fd = conn_open(&cfg);
	if (fd < 0)
		return 1;

	if (!conn_register(fd, &cfg)) {
		log_line("Error: the scheduler did not accept the registration.");
		close(fd);
		return 1;
	}

	for (;;) {
		loop_run(fd);

		// todo (5): kill running jobs before registering again
		fd = conn_reconnect(&cfg);
		if (fd < 0) {
			log_line("Error: could not reach the scheduler after %d retries, giving up.", RECONNECT_RETRIES);
			return 1;
		}
	}
}
