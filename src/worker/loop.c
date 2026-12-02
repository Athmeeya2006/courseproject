#include "worker.h"

static bool prompt_shown = false;
static bool stdin_open = true;
static volatile sig_atomic_t interrupted = 0;
static volatile sig_atomic_t terminated = 0;
static bool draining = false;
// the scheduler's DRAIN_OK: every job it gave us has arrived, so once they're done we may leave
static bool drain_confirmed = false;

static void show_prompt(void) {
	printf("worker> ");
	fflush(stdout);
	prompt_shown = true;
}

// a log line must not start on the same line as a waiting prompt
void prompt_hide(void) {
	if (prompt_shown) {
		printf("\n");
		fflush(stdout);
		prompt_shown = false;
	}
}

// after log lines: show the prompt again if commands can still be typed
void prompt_restore(void) {
	if (stdin_open && !prompt_shown)
		show_prompt();
}

static void on_interrupt(int sig) {
	(void)sig;
	interrupted = 1;
}

static void on_terminate(int sig) {
	(void)sig;
	terminated = 1;
}

// `drain` and Ctrl+C; if sending fails, the next read or heartbeat finds the connection gone
static void start_drain(int fd) {
	prompt_hide();
	if (draining) {
		log_line("Already draining. Active jobs left: %d.", jobs_active());
		return;
	}
	draining = true;
	log_line("Draining initiated locally.");
	if (jobs_active() > 0)
		log_line("Waiting for the active jobs to finish: %d.", jobs_active());
	proto_send(fd, MSG_DRAIN, NULL, 0);
}

static void run_command(int fd, const char *line) {
	if (strcmp(line, "drain") == 0)
		start_drain(fd);
	else
		log_line("Unknown command '%s'. The only command is 'drain'.", line);
}

static void read_commands(int fd) {
	static char input[256];
	static size_t input_len = 0;

	ssize_t n = read(STDIN_FILENO, input + input_len, sizeof(input) - 1 - input_len);
	if (n <= 0) {
		// stdin closed (e.g. started with < /dev/null): no more commands, but keep working
		stdin_open = false;
		prompt_hide();
		return;
	}
	input_len += (size_t)n;

	size_t start = 0;
	for (size_t i = 0; i < input_len; i++) {
		if (input[i] != '\n')
			continue;
		input[i] = '\0';
		// pressing Enter already ended the prompt's line
		prompt_shown = false;
		if (input[start] != '\0')
			run_command(fd, input + start);
		show_prompt();
		start = i + 1;
	}
	memmove(input, input + start, input_len - start);
	input_len -= start;

	if (input_len == sizeof(input) - 1) {
		prompt_hide();
		log_line("Command too long, ignored.");
		input_len = 0;
		show_prompt();
	}
}

// wake up for the job checks, or for the next heartbeat if that comes first
static int poll_timeout_ms(long last_heartbeat_ms) {
	long wait = last_heartbeat_ms + HEARTBEAT_MS - now_ms();
	if (wait < 0)
		return 0;
	if (wait > WORKER_TICK_MS)
		return WORKER_TICK_MS;
	return (int)wait;
}

static bool send_heartbeat(int fd, int cores) {
	struct buf b;

	buf_init(&b);
	buf_put_u32(&b, (uint32_t)hostinfo_cpu_load(cores));
	jobs_put_usage(&b);
	int rc = buf_send(fd, MSG_HEARTBEAT, &b);
	buf_free(&b);
	return rc == 0;
}

// after our last message, wait for the scheduler to close its side: closing with its late
// messages unread would reset the connection, and our final output could be lost
static void close_gracefully(int fd) {
	shutdown(fd, SHUT_WR);

	struct pollfd pfd;
	pfd.fd = fd;
	pfd.events = POLLIN;
	pfd.revents = 0;
	char junk[4096];
	while (poll(&pfd, 1, DRAIN_EXIT_WAIT_MS) > 0 && read(fd, junk, sizeof(junk)) > 0)
		continue;
	close(fd);
}

// returns when the connection is gone: true if the worker should exit (it was draining or got SIGTERM/SIGHUP), false to reconnect;
// cores is what this worker offers
bool loop_run(int fd, int cores) {
	// we just registered, so the first heartbeat is due one interval from now
	long last_heartbeat_ms = now_ms();
	hostinfo_cpu_start();

	if (stdin_open)
		show_prompt();

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	// no SA_RESTART, so poll() returns EINTR; whole-message reads and writes retry on EINTR
	sa.sa_handler = on_interrupt;
	sigaction(SIGINT, &sa, NULL);
	// `kill <pid>` or a closed terminal: our jobs must not outlive us, since the scheduler runs them again elsewhere
	sa.sa_handler = on_terminate;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	bool drained = false;
	while (!drained) {
		if (terminated) {
			prompt_hide();
			log_line("Terminated: stopping the jobs and exiting.");
			break;
		}
		// Ctrl+C is handled exactly like `drain`
		if (interrupted) {
			interrupted = 0;
			start_drain(fd);
			prompt_restore();
		}

		struct pollfd pfds[2];
		nfds_t n = 1;

		pfds[0].fd = fd;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		if (stdin_open) {
			pfds[1].fd = STDIN_FILENO;
			pfds[1].events = POLLIN;
			pfds[1].revents = 0;
			n = 2;
		}

		if (poll(pfds, n, poll_timeout_ms(last_heartbeat_ms)) < 0) {
			if (errno == EINTR)
				continue;
			prompt_hide();
			log_line("Error: poll failed: %s", strerror(errno));
			break;
		}

		if (pfds[0].revents != 0) {
			uint32_t type;
			uint8_t *payload;
			size_t len;

			if (proto_recv(fd, &type, &payload, &len) < 0) {
				prompt_hide();
				log_line("Lost connection to the scheduler.");
				break;
			}
			if (type != MSG_BINARY_CHUNK && type != MSG_DRAIN_OK)
				prompt_hide();
			bool ok = true;
			if (type == MSG_JOB_ASSIGN)
				ok = jobs_assign(fd, payload, len);
			else if (type == MSG_BINARY_CHUNK)
				ok = jobs_file(fd, payload, len);
			else if (type == MSG_JOB_KILL)
				ok = jobs_kill(fd, payload, len);
			else if (type == MSG_CHECKPOINT_DATA)
				ok = checkpoint_receive(payload, len);
			else if (type == MSG_DRAIN_OK && draining)
				drain_confirmed = true;
			else
				log_line("Ignoring unexpected message type %u", type);
			free(payload);
			if (!ok) {
				log_line("Error: the scheduler sent a job that doesn't parse; dropping the connection.");
				break;
			}
			prompt_restore();
		}

		if (n == 2 && pfds[1].revents != 0)
			read_commands(fd);

		jobs_check(fd);

		// jobs_check sent each finished job's last output and JOB_DONE
		if (drain_confirmed && jobs_active() == 0) {
			prompt_hide();
			log_line("Drain complete (0 active jobs). Exiting gracefully.");
			drained = true;
			continue;
		}

		if (now_ms() - last_heartbeat_ms >= HEARTBEAT_MS) {
			if (!send_heartbeat(fd, cores)) {
				prompt_hide();
				log_line("Lost connection to the scheduler.");
				break;
			}
			last_heartbeat_ms = now_ms();
		}
	}

	// while reconnecting there are no jobs, so these signals end the worker at once again
	signal(SIGINT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	if (drained) {
		close_gracefully(fd);
		return true;
	}
	close(fd);
	if (terminated)
		return true;
	// the scheduler runs our jobs again elsewhere once we count as DEAD, so there's nothing left to drain
	if (draining)
		log_line("Lost the connection while draining: stopping the jobs and exiting.");
	return draining;
}
