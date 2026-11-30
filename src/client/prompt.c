#include "client.h"

static const struct config *config;
static int sched_fd = -1;
static bool waiting = false; // a command was sent and its REPLY hasn't arrived yet
static uint32_t waiting_for; // the message type of that command
static char input[1024];
static size_t input_len = 0;

static void show_prompt(void) {
	printf("client> ");
	fflush(stdout);
}

// runs the complete lines typed so far, stopping at a command that waits for its reply
static void run_input(void) {
	size_t start = 0;

	for (size_t i = 0; i < input_len && !waiting; i++) {
		if (input[i] != '\n')
			continue;
		input[i] = '\0';
		waiting = command_run(sched_fd, input + start, &waiting_for);
		start = i + 1;
		if (!waiting)
			show_prompt();
	}
	memmove(input, input + start, input_len - start);
	input_len -= start;
}

// returns false if stdin was closed
static bool read_input(void) {
	ssize_t n = read(STDIN_FILENO, input + input_len, sizeof(input) - 1 - input_len);
	if (n <= 0)
		return false;
	input_len += (size_t)n;

	run_input();

	if (input_len == sizeof(input) - 1) {
		printf("\n[Client] Line too long, ignored.\n");
		input_len = 0;
		show_prompt();
	}
	return true;
}

// returns false if the payload doesn't parse
static bool handle_message(uint32_t type, const uint8_t *payload, size_t len) {
	struct reader r;
	reader_init(&r, payload, len);

	if (type == MSG_REPLY) {
		uint32_t status = reader_u32(&r);
		const uint8_t *text;
		size_t text_len = reader_bytes(&r, &text);
		if (r.failed)
			return false;
		if (!waiting) {
			printf("\n[Client] Ignoring a reply to no command.\n");
			show_prompt();
			return true;
		}

		command_reply(waiting_for, status, text, text_len);
		waiting = false;
		show_prompt();
		run_input(); // lines typed while we waited
		return true;
	}

	if (type == MSG_EVENT) {
		const uint8_t *text;
		size_t text_len = reader_bytes(&r, &text);
		if (r.failed)
			return false;
		if (waiting) {
			printf("[Event] %.*s\n", (int)text_len, (const char *)text);
			fflush(stdout);
			return true;
		}
		printf("\n[Event] %.*s\n", (int)text_len, (const char *)text);
		show_prompt();
		return true;
	}

	printf("\n[Client] Ignoring unexpected message type %u.\n", type);
	show_prompt();
	return true;
}

// the connection dropped: log back in without asking for the name, or give up
static bool reconnect(void) {
	close(sched_fd);
	printf("\n[Client] Lost connection to the scheduler.\n");
	if (waiting) {
		// resending could run a command twice, e.g. submit the same job again
		printf("[Client] The last command may or may not have gone through. Check, or run it again.\n");
		waiting = false;
	}

	sched_fd = conn_reconnect(config);
	if (sched_fd < 0) {
		fprintf(stderr, "[Client] Error: could not reach the scheduler after %d retries, giving up.\n", RECONNECT_RETRIES);
		return false;
	}
	show_prompt();
	run_input();
	return true;
}

// returns false if it had to give up on the scheduler
bool prompt_run(int fd, const struct config *cfg) {
	config = cfg;
	sched_fd = fd;

	show_prompt();
	for (;;) {
		struct pollfd pfds[2];
		nfds_t n = 1;

		pfds[0].fd = sched_fd;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		// typed lines stay in stdin until the reply arrives
		if (!waiting) {
			pfds[1].fd = STDIN_FILENO;
			pfds[1].events = POLLIN;
			pfds[1].revents = 0;
			n = 2;
		}

		if (poll(pfds, n, -1) < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "[Client] Error: poll failed: %s\n", strerror(errno));
			close(sched_fd);
			return false;
		}

		if (pfds[0].revents != 0) {
			uint32_t type;
			uint8_t *payload;
			size_t len;

			bool ok = proto_recv(sched_fd, &type, &payload, &len) == 0;
			if (ok) {
				ok = handle_message(type, payload, len);
				if (!ok)
					printf("\n[Client] Error: the scheduler sent a message that doesn't parse (type %u).\n", type);
				free(payload);
			}
			if (!ok) {
				if (!reconnect())
					return false;
				continue;
			}
		}

		if (n == 2 && pfds[1].revents != 0 && !read_input()) {
			printf("\n");
			break;
		}
	}

	close(sched_fd);
	return true;
}
