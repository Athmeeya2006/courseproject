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
	long waited_ms; // time spent QUEUED before it last started; aging goes on from there after a requeue
	int attempts;   // times it has started running
	int worker_id;  // 0 until it runs, and again when it is requeued
	// cancelled while running: its cores and RAM stay booked on worker_id until the worker confirms the kill
	bool release_pending;
	char diagnosis[128];
	char wait_reason[128];
	int skipped_for;
	bool preemptible;
	int preempted_by;
	int held_for;
	int group;
	int *deps;
	int dep_count;
	// 5D: live figures from the heartbeats while it runs, then the final ones from JOB_DONE
	bool usage_live;
	bool usage_final;
	uint64_t rss_kb;
	uint64_t peak_kb;
	uint64_t page_faults;
	uint64_t cpu_ms;
	struct buf output;
	char hash[HASH_HEX_LEN + 1]; // the program file's SHA-256; "" until hashed, and always for a PATH command
	uint64_t size;               // the file's size when it was hashed
	time_t mtime;                // its modification time then; a change means hashing it again
	bool hashing;                // a hasher process is working on it
	bool sending;
	int file_fd;
	uint64_t file_left;
	// a CACHE_MISS found the file changed or unreadable: requeued once the worker confirms the kill
	bool resend_failed;
	// 14: the latest checkpoint. Its bytes are freed once the job has ended; its number, size and time stay for status
	struct buf checkpoint;
	int checkpoint_seq; // 0 until the first; counted here, so it goes on across workers
	size_t checkpoint_size;
	long checkpoint_ms; // when it arrived
	bool migrating;     // migrate sent the kill; its JOB_DONE puts it back in the queue
	int migrated_from;  // the next pass avoids this worker if another one qualifies; 0 once it starts again
};

struct job *job_add(void);
struct job *job_find(int id);
void job_add_output(struct job *j, const uint8_t *data, size_t len);
void job_fail(struct job *j, const char *reason);
void job_ended(struct job *j);
void jobs_tell_owners(int worker_id, const char *text);
int jobs_total(void);
int jobs_queued(void);
void jobs_rescue(int worker_id);
const char *job_state_name(enum job_state state);

#endif
