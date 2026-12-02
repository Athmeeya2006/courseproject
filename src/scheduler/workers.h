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
	int cpu_load;           // percent of the cores it offers, from the last heartbeat; 0 before the first
	long last_heartbeat_ms; // or when it registered, before the first heartbeat
	struct conn *conn;      // NULL once the connection is gone
	int kept_for;           // a priority 1 job that preempted jobs here: the room is kept for it until it starts (10)
	bool kept_active;       // that job was already reached in this pass, so the jobs after it can't use this worker
	// the hashes of the programs in its cache, exactly as it last reported them (REGISTER, CACHE_LIST)
	char (*cached)[HASH_HEX_LEN + 1];
	int cached_count;
};

extern struct worker workers[MAX_WORKERS];

struct job;

struct worker *worker_add(struct conn *c, int cores, int ram_mb, int gpus);
void worker_disconnected(struct worker *w);
void worker_drain(struct worker *w);
void workers_check_heartbeats(void);
struct worker *worker_find(int id);
void worker_take(struct worker *w, const struct job *j);
void worker_release(struct worker *w, const struct job *j);
bool worker_kill_job(struct worker *w, int job_id, enum kill_reason reason);
bool worker_read_cached(struct worker *w, struct reader *r);
bool worker_has_program(const struct worker *w, const char *hash);
void worker_forget_program(struct worker *w, const char *hash);
const char *worker_state_name(enum worker_state state);

#endif
