#ifndef PROTO_H
#define PROTO_H

// frame: u32 type, u32 payload length (both big-endian), then the payload
// strings in a payload are a u32 length followed by the bytes, no NUL

enum msg_type {
	MSG_HELLO = 1,   // client -> scheduler: str username, the first message
	MSG_HELLO_OK,    // scheduler -> client: empty, the login was accepted
	MSG_REGISTER,    // worker -> scheduler: u32 cores, u32 ram_mb, u32 gpus, the first message
	MSG_REGISTER_OK, // scheduler -> worker: u32 worker_id
	MSG_NODES,       // client -> scheduler: empty, asks for the worker list
	MSG_REPLY,       // scheduler -> client: u32 status (enum reply_status), str text to print; one per command
	MSG_SUBMIT,      // client -> scheduler: str path, u32 cores, u32 ram_mb, u32 time_s, u32 prio, u32 gpus
	MSG_STATUS,      // client -> scheduler: u32 job_id
	MSG_JOB_ASSIGN,  // scheduler -> worker: u32 job_id, str name, str hash, u64 size, u32 cached, u32 ram_mb, u32 time_s
	MSG_JOB_OUTPUT,
	MSG_JOB_DONE,
	MSG_EVENT,
	MSG_JOB_FILE,
};

// the text of an OK reply to SUBMIT is just the new job ID, e.g. "7"
enum reply_status {
	REPLY_OK,
	REPLY_ERROR,
	REPLY_QUEUE_FULL,
};

#endif
