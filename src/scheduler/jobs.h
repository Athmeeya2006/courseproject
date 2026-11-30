#ifndef SCHEDULER_JOBS_H
#define SCHEDULER_JOBS_H

struct job {
	int id;
	enum job_state state;
	char user[USERNAME_MAX_LEN + 1];
	char path[PATH_MAX]; // an absolute file path, or a bare command name the worker finds in PATH
	int cores;
	int ram_mb;
	int time_s;
	int prio;
	int gpus;
	int eff_prio;   // prio after aging (PRIORITY only)
	long queued_ms; // when it entered the queue, for aging
	int worker_id;  // 0 until it runs
	char diagnosis[128];
	struct buf output;
	bool sending;
	int file_fd;
	uint64_t file_left;
};

struct job *job_add(void);
struct job *job_find(int id);
void job_add_output(struct job *j, const uint8_t *data, size_t len);
int jobs_total(void);
int jobs_queued(void);
const char *job_state_name(enum job_state state);

#endif
