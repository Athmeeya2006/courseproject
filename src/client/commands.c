#include "client.h"

// splits a line on spaces and tabs; returns the number of words, or -1 if there are more than max
static int split_words(char *line, char *words[], int max) {
	int n = 0;

	char *w = strtok(line, " \t\r");
	while (w != NULL) {
		if (n == max)
			return -1;
		words[n] = w;
		n++;
		w = strtok(NULL, " \t\r");
	}
	return n;
}

static void submit_usage(void) {
	printf("[Client] Usage: submit <binary> -cores <num> -ram <MB> -time <sec> -prio <%d-%d> [-gpu <num>] [-group <id>] [-depends-on <ids,gN>] [-every <sec>] [-preemptible]\n", PRIO_HIGHEST, PRIO_LOWEST);
}

// returns true if it sent the job
static bool send_submit(int fd, char *words[], int n) {
	if (n < 2) {
		submit_usage();
		return false;
	}
	const char *binary = words[1];

	int cores = 0;
	int ram_mb = 0;
	int time_s = 0;
	int prio = 0;
	int gpus = 0;
	int group = 0;
	const char *depends = "";
	int every = 0;
	bool preemptible = false;
	bool has_cores = false;
	bool has_ram = false;
	bool has_time = false;
	bool has_prio = false;

	for (int i = 2; i < n; i += 2) {
		const char *flag = words[i];
		bool ok;

		if (strcmp(flag, "-preemptible") == 0) {
			preemptible = true;
			i--;
			continue;
		}
		if (i + 1 >= n) {
			printf("[Client] Error: %s needs a value.\n", flag);
			return false;
		}
		const char *val = words[i + 1];

		if (strcmp(flag, "-cores") == 0) {
			ok = parse_int(val, 1, INT_MAX, &cores);
			has_cores = true;
		} else if (strcmp(flag, "-ram") == 0) {
			ok = parse_int(val, 1, INT_MAX, &ram_mb);
			has_ram = true;
		} else if (strcmp(flag, "-time") == 0) {
			ok = parse_int(val, 1, INT_MAX, &time_s);
			has_time = true;
		} else if (strcmp(flag, "-prio") == 0) {
			ok = parse_int(val, PRIO_HIGHEST, PRIO_LOWEST, &prio);
			has_prio = true;
		} else if (strcmp(flag, "-gpu") == 0) {
			ok = parse_int(val, 0, INT_MAX, &gpus);
		} else if (strcmp(flag, "-group") == 0) {
			ok = parse_int(val, 1, INT_MAX, &group);
		} else if (strcmp(flag, "-every") == 0) {
			ok = parse_int(val, 1, INT_MAX, &every);
		} else if (strcmp(flag, "-depends-on") == 0) {
			ok = strlen(val) < 1000;
			depends = val;
		} else {
			printf("[Client] Error: unknown flag '%s'.\n", flag);
			submit_usage();
			return false;
		}

		if (!ok) {
			printf("[Client] Error: invalid value '%s' for %s.\n", val, flag);
			return false;
		}
	}

	if (every > 0 && depends[0] != '\0') {
		printf("[Client] Error: -every can't be combined with -depends-on.\n");
		return false;
	}
	if (!has_cores || !has_ram || !has_time || !has_prio) {
		printf("[Client] Error: -cores, -ram, -time and -prio are required.\n");
		submit_usage();
		return false;
	}

	// a name without '/' is a command the worker finds in its PATH; a file gets its full path,
	// because the scheduler may have been started in a different folder
	char path[PATH_MAX];
	if (strchr(binary, '/') == NULL) {
		snprintf(path, sizeof(path), "%s", binary);
	} else if (realpath(binary, path) == NULL) {
		printf("[Client] Error: cannot find '%s': %s\n", binary, strerror(errno));
		return false;
	}

	struct buf b;
	buf_init(&b);
	buf_put_str(&b, path);
	buf_put_u32(&b, (uint32_t)cores);
	buf_put_u32(&b, (uint32_t)ram_mb);
	buf_put_u32(&b, (uint32_t)time_s);
	buf_put_u32(&b, (uint32_t)prio);
	buf_put_u32(&b, (uint32_t)gpus);
	buf_put_u32(&b, (uint32_t)group);
	buf_put_str(&b, depends);
	buf_put_u32(&b, (uint32_t)every);
	buf_put_u32(&b, preemptible);
	if (b.failed) {
		printf("[Client] Error: out of memory.\n");
		buf_free(&b);
		return false;
	}
	// a failed send means the socket is broken; the next poll() sees that and reconnects
	buf_send(fd, MSG_SUBMIT, &b);
	buf_free(&b);
	return true;
}

// a command whose only argument is a job ID (status, cancel, migrate); returns true if it sent the request
static bool send_job_id(int fd, uint32_t type, char *words[], int n) {
	int id;

	if (n != 2) {
		printf("[Client] Usage: %s <job_id>\n", words[0]);
		return false;
	}
	if (!parse_int(words[1], 1, INT_MAX, &id)) {
		printf("[Client] Error: invalid job ID '%s'.\n", words[1]);
		return false;
	}

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)id);
	buf_send(fd, type, &b);
	buf_free(&b);
	return true;
}

static int logs_job = 0;         // the job of the last `logs` command
static bool logs_follow = false; // and whether it had -f

// logs <job_id> [-f]; returns true if it sent the request
static bool send_logs(int fd, char *words[], int n) {
	int id;

	bool follow = n == 3 && strcmp(words[2], "-f") == 0;
	if (n != 2 && !follow) {
		printf("[Client] Usage: logs <job_id> [-f]\n");
		return false;
	}
	if (!parse_int(words[1], 1, INT_MAX, &id)) {
		printf("[Client] Error: invalid job ID '%s'.\n", words[1]);
		return false;
	}
	logs_job = id;
	logs_follow = follow;

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)id);
	buf_put_u32(&b, follow);
	buf_send(fd, MSG_LOGS, &b);
	buf_free(&b);
	return true;
}

// after an OK reply to `logs`: the job to follow, or 0 if it was a plain `logs`
int command_follow_job(void) {
	if (logs_follow)
		return logs_job;
	return 0;
}

// returns true if it sent a command, which then waits for its reply; sent_type says which
bool command_run(int fd, char *line, uint32_t *sent_type) {
	char *words[32];
	int n = split_words(line, words, (int)(sizeof(words) / sizeof(words[0])));

	if (n == 0)
		return false;
	if (n < 0) {
		printf("[Client] Too many words in the command.\n");
		return false;
	}

	if (strcmp(words[0], "nodes") == 0) {
		if (n != 1) {
			printf("[Client] Usage: nodes\n");
			return false;
		}
		*sent_type = MSG_NODES;
		// a failed send means the socket is broken; the next poll() sees that and reconnects
		proto_send(fd, MSG_NODES, NULL, 0);
		return true;
	}
	if (strcmp(words[0], "submit") == 0) {
		*sent_type = MSG_SUBMIT;
		return send_submit(fd, words, n);
	}
	if (strcmp(words[0], "status") == 0) {
		*sent_type = MSG_STATUS;
		return send_job_id(fd, MSG_STATUS, words, n);
	}
	if (strcmp(words[0], "cancel") == 0) {
		*sent_type = MSG_CANCEL;
		return send_job_id(fd, MSG_CANCEL, words, n);
	}
	if (strcmp(words[0], "migrate") == 0) {
		*sent_type = MSG_MIGRATE;
		return send_job_id(fd, MSG_MIGRATE, words, n);
	}
	if (strcmp(words[0], "crons") == 0) {
		if (n != 1) {
			printf("[Client] Usage: crons\n");
			return false;
		}
		*sent_type = MSG_CRONS;
		proto_send(fd, MSG_CRONS, NULL, 0);
		return true;
	}
	if (strcmp(words[0], "cancel-cron") == 0) {
		*sent_type = MSG_CANCEL_CRON;
		return send_job_id(fd, MSG_CANCEL_CRON, words, n);
	}
	if (strcmp(words[0], "logs") == 0) {
		*sent_type = MSG_LOGS;
		return send_logs(fd, words, n);
	}

	printf("[Client] Unknown command '%s'.\n", words[0]);
	return false;
}

void command_reply(uint32_t sent_type, uint32_t status, const uint8_t *text, size_t len) {
	if (status == REPLY_ERROR) {
		printf("[Client] Error: %.*s\n", (int)len, (const char *)text);
		return;
	}
	if (status == REPLY_QUEUE_FULL) {
		printf("[Client] %.*s\n", (int)len, (const char *)text);
		return;
	}
	if (sent_type == MSG_SUBMIT && len > 5 && memcmp(text, "cron ", 5) == 0) {
		printf("[Client] Recurring job registered.\n");
		printf("[Client] Template ID assigned: %.*s\n", (int)len - 5, (const char *)text + 5);
		return;
	}
	if (sent_type == MSG_SUBMIT) {
		const char *space = memchr(text, ' ', len);
		if (space == NULL) {
			printf("[Client] Job submitted.\n");
			printf("[Client] Job ID assigned: %.*s\n", (int)len, (const char *)text);
			return;
		}
		int id_len = (int)(space - (const char *)text);
		int rest_len = (int)(len - (size_t)id_len - 1);
		printf("[Client] Job submitted (%.*s).\n", rest_len, space + 1);
		printf("[Client] Job ID assigned: %.*s\n", id_len, (const char *)text);
		return;
	}
	if (sent_type == MSG_CANCEL || sent_type == MSG_CANCEL_CRON || sent_type == MSG_MIGRATE) {
		printf("[Client] %.*s\n", (int)len, (const char *)text);
		return;
	}
	// the job's output, exactly as it printed it
	if (sent_type == MSG_LOGS) {
		if (len == 0 && !logs_follow)
			printf("[Client] Job %d has no output yet.\n", logs_job);
		output_print(text, len);
		if (!logs_follow)
			output_newline();
		return;
	}

	if (len > 0) {
		fwrite(text, 1, len, stdout);
		printf("\n");
	}
}
