#ifndef WORKER_JOBS_H
#define WORKER_JOBS_H

struct job {
	bool used;
	int id;
	char name[NAME_MAX + 1]; // the program, run by name
	int ram_mb;
	int time_s;
	pid_t pid;
	int log_fd;
	bool transferred;
	bool receiving;
	int file_fd;
	uint64_t size;
	uint64_t received;
	SHA256_CTX sha;
	char hash[HASH_HEX_LEN + 1];
};

bool jobs_assign(int sched_fd, const uint8_t *payload, size_t len);
bool jobs_file(int sched_fd, const uint8_t *payload, size_t len);
void jobs_check(int sched_fd);

#endif
