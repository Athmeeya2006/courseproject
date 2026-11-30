#ifndef SCHEDULER_WORKERS_H
#define SCHEDULER_WORKERS_H

struct worker {
	bool used;
	int id;
	enum worker_state state;
	int cores;
	int ram_mb;
	int gpus;
	int free_cores;
	int free_ram_mb;
	int free_gpus;
	int running_jobs;
	struct conn *conn; // NULL once the connection is gone
};

extern struct worker workers[MAX_WORKERS];

struct job;

struct worker *worker_add(struct conn *c, int cores, int ram_mb, int gpus);
struct worker *worker_find(int id);
void worker_take(struct worker *w, const struct job *j);
void worker_release(struct worker *w, const struct job *j);
const char *worker_state_name(enum worker_state state);

#endif
