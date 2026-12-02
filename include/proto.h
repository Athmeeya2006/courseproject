#ifndef PROTO_H
#define PROTO_H

// frame: u32 type, u32 payload length (both big-endian), then the payload
// strings in a payload are a u32 length followed by the bytes, no NUL

enum msg_type {
	MSG_HELLO = 1,    // client -> scheduler: str username, the first message
	MSG_HELLO_OK,     // scheduler -> client: empty, the login was accepted
	MSG_REGISTER,     // worker -> scheduler: u32 cores, u32 ram_mb, u32 gpus, u32 count, then count str hashes of the programs it has cached; the first message
	MSG_REGISTER_OK,  // scheduler -> worker: u32 worker_id
	MSG_NODES,        // client -> scheduler: empty, asks for the worker list
	MSG_REPLY,        // scheduler -> client: u32 status (enum reply_status), str text to print; one per command
	MSG_SUBMIT,       // client -> scheduler: str path, u32 cores, u32 ram_mb, u32 time_s, u32 prio, u32 gpus
	MSG_STATUS,       // client -> scheduler: u32 job_id
	MSG_JOB_ASSIGN,   // scheduler -> worker: u32 job_id, str name, str hash, u64 size, u32 cached, u32 ram_mb, u32 time_s
	MSG_HEARTBEAT,    // worker -> scheduler: u32 cpu_load (0-100), u32 started jobs, then per job u32 job_id, u64 rss_kb, u64 page_faults, u64 cpu_ms (whole process group)
	MSG_JOB_OUTPUT,   // worker -> scheduler: u32 job_id, bytes new output from output.log
	MSG_JOB_DONE,     // worker -> scheduler: u32 job_id, u32 completed (1) or failed (0), str diagnosis, u64 peak_kb, u64 page_faults, u64 cpu_ms (all 0 if it never started)
	MSG_EVENT,        // scheduler -> client: str text, printed as "[Event] <text>"; can arrive at any time
	MSG_BINARY_CHUNK, // scheduler -> worker: u32 job_id, bytes the next piece of the program file (up to BINARY_CHUNK_SIZE)
	MSG_CANCEL,       // client -> scheduler: u32 job_id
	MSG_JOB_KILL,     // scheduler -> worker: u32 job_id, u32 reason (enum kill_reason); the worker answers with JOB_DONE
	MSG_LOGS,         // client -> scheduler: u32 job_id, u32 follow; the REPLY's text is the output so far
	MSG_LOGS_STOP,    // client -> scheduler: u32 job_id; stop following it (Ctrl+C)
	MSG_LOG_DATA,     // scheduler -> client: u32 job_id, bytes new output of the job it follows
	MSG_LOG_END,      // scheduler -> client: u32 job_id, u32 finished (1: the job ended, 0: stopped on request); one per follow
	MSG_DRAIN,        // worker -> scheduler: empty; it takes no new jobs and leaves once its jobs are done (drain / Ctrl+C)
	MSG_DRAIN_OK,     // scheduler -> worker: empty; every JOB_ASSIGN sent before it has already arrived
	MSG_CRONS,
	MSG_CANCEL_CRON,
	MSG_CACHE_LIST,      // worker -> scheduler: u32 count, then count str hashes; everything in its cache, sent after it stores a new program
	MSG_CACHE_MISS,      // worker -> scheduler: u32 job_id, str hash; the program JOB_ASSIGN said it had is gone, so it waits for BINARY_CHUNKs
	MSG_CHECKPOINT,      // worker -> scheduler: u32 job_id, bytes the job's new $OSN_CHECKPOINT_DIR/state (at most CHECKPOINT_MAX); the scheduler numbers them
	MSG_MIGRATE,         // client -> scheduler: u32 job_id; move a RUNNING job to another worker
	MSG_CHECKPOINT_DATA, // scheduler -> worker: u32 job_id, u32 seq, bytes the state file to resume from; sent right before that job's JOB_ASSIGN
};

// why the scheduler wants a running job killed
enum kill_reason {
	KILL_CANCEL,
	KILL_PREEMPT,
	KILL_REQUEUE, // after a CACHE_MISS the program can't be sent any more; it goes back to the queue to be hashed again
	KILL_MIGRATE, // SIGTERM, so the job can save a last checkpoint, then SIGKILL after MIGRATE_GRACE_MS
};

// the text of an OK reply to SUBMIT is just the new job ID, e.g. "7"
enum reply_status {
	REPLY_OK,
	REPLY_ERROR,
	REPLY_QUEUE_FULL,
};

#endif
