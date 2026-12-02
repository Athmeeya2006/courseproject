#ifndef WORKER_JOBS_H
#define WORKER_JOBS_H

struct job {
	bool used;
	int id;
	char name[NAME_MAX + 1]; // the program, run by name
	int ram_mb;
	int time_s;
	pid_t pid;
	long started_ms;      // when it was forked, for the wall-clock deadline
	char kill_reason[64]; // set when the worker kills it itself; reported instead of the signal
	// its whole process group as last measured (usage_scan); peak_kb is the most RAM seen
	uint64_t rss_kb;
	uint64_t page_faults;
	uint64_t cpu_ms;
	uint64_t peak_kb;
	int log_fd;
	bool transferred;
	bool receiving;
	int file_fd;
	uint64_t size;
	uint64_t received;
	SHA256_CTX sha;
	char hash[HASH_HEX_LEN + 1];
	long long checkpoint_mtime; // of the last state file sent, so each checkpoint goes once
	bool migrating;             // migrate sent it SIGTERM; however it ends, it's reported as migrated
	long sigkill_ms;            // when it gets SIGKILL if it's still running; 0 once sent
};

bool jobs_init_user(void);
bool jobs_assign(int sched_fd, const uint8_t *payload, size_t len);
bool jobs_file(int sched_fd, const uint8_t *payload, size_t len);
void jobs_check(int sched_fd);
void jobs_reap(void);
void jobs_kill_all(void);
bool jobs_kill(int sched_fd, const uint8_t *payload, size_t len);
void jobs_put_usage(struct buf *b);
bool jobs_using(const char *hash);
int jobs_active(void);

#endif
