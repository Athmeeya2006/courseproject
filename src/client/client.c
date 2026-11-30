#include "client.h"

int main(int argc, char *argv[]) {
	struct config cfg;

	if (!config_parse(argc, argv, &cfg)) {
		config_usage(argv[0]);
		return EXIT_FAILURE;
	}

	// a closed scheduler socket must give us EPIPE, not kill the client
	signal(SIGPIPE, SIG_IGN);
	// unbuffered, so fgets() at the username prompt can't hide later lines from the prompt loop's read()
	setvbuf(stdin, NULL, _IONBF, 0);

	int fd = conn_open(&cfg);
	if (fd < 0)
		return EXIT_FAILURE;

	if (!cfg.has_username) {
		if (!login_prompt_username(cfg.username)) {
			printf("\n");
			close(fd);
			return EXIT_FAILURE;
		}
		cfg.has_username = true;
	}

	if (!login_hello(fd, cfg.username)) {
		fprintf(stderr, "[Client] Error: the scheduler did not accept the login.\n");
		close(fd);
		return EXIT_FAILURE;
	}
	printf("Logged in as %s.\n", cfg.username);

	if (!prompt_run(fd, &cfg))
		return EXIT_FAILURE;
	return EXIT_SUCCESS;
}
