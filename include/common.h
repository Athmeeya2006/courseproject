#ifndef COMMON_H
#define COMMON_H

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "sha256.h"

#define DEFAULT_DISCOVERY_PORT 9999
#define DISCOVERY_TIMEOUT_MS   2000
#define DISCOVERY_RETRIES      3
#define DISCOVERY_REQUEST      "OSN_DISCOVER"
#define DISCOVERY_REPLY_PREFIX "OSN_SCHEDULER " // followed by the TCP port

#define RECONNECT_RETRIES       8   // after a dropped connection; then give up
#define RECONNECT_FIRST_WAIT_MS 500 // doubles before each retry: 0.5, 1, 2 ... 64 s

#define LISTEN_BACKLOG     64
#define MAX_CONNECTIONS    128                  // scheduler's connection table
#define MAX_WORKERS        128                  // scheduler's worker table; when full, the oldest DEAD record is reused
#define FIRST_WORKER_ID    1001                 // like the spec's examples; IDs are never reused
#define SEND_QUEUE_MAX     (4u * 1024u * 1024u) // a peer with more than this unsent gets disconnected
#define USERNAME_MAX_LEN   31
#define JOB_QUEUE_MAX      1024 // QUEUED jobs; a submit past this gets QUEUE_FULL
#define PRIO_HIGHEST       1
#define PRIO_LOWEST        3
#define TICK_MS            1000 // the scheduler runs a scheduling pass at least this often
#define AGING_SECONDS      10   // each this many seconds in the queue improves a job's priority by 1 (PRIORITY)
#define WORKER_MAX_JOBS    64   // jobs one worker runs at once
#define WORKER_TICK_MS     500  // how often the worker checks on its jobs
#define DRAIN_EXIT_WAIT_MS 2000 // a drained worker waits at most this long for the scheduler to close the connection
#define MIGRATE_GRACE_MS   2000 // migrate: SIGTERM first, then SIGKILL this long after if the job is still running
#define JOB_MAX_PROCESSES  64   // RLIMIT_NPROC for jobs; it counts every process of the user they run as
#define JOB_AS_MULTIPLE    2    // RLIMIT_AS is this times -ram; the worker itself kills a job over -ram resident
#define HEARTBEAT_MS       2000 // how often the worker sends a heartbeat
#define HEARTBEAT_GRACE_MS 500  // a heartbeat counts as missed this long after it was due
#define DEAD_AFTER_MISSES  3    // missed heartbeats in a row that make a worker DEAD
#define MAX_ATTEMPTS       3    // a job lost on this many workers becomes FAILED_PERMANENT
#define HASH_HEX_LEN       64   // a SHA-256 written as hex
#define OUTPUT_KEEP        (64 * 1024)
#define BINARY_CHUNK_SIZE  (512 * 1024)    // a program file goes to the worker in pieces this big
#define HASHERS_MAX        4               // processes the scheduler runs at once to hash program files
#define CACHE_DIR          "cache"         // the worker's program cache, relative to where it runs; OSN_CACHE_DIR overrides it
#define CACHE_SIZE_MB      512             // the most its programs may take together; OSN_CACHE_SIZE_MB overrides it
#define CHECKPOINT_MAX     (64 * 1024)     // a job's checkpoint file; a bigger one isn't sent
#define MSG_HEADER_SIZE    8               // u32 type + u32 length
#define MSG_MAX_PAYLOAD    (1024u * 1024u) // bigger data, like binaries, goes in chunks

struct sched_addr {
	bool set;
	char host[INET_ADDRSTRLEN];
	int port;
};

#include "args.h"
#include "clock.h"
#include "discovery.h"
#include "hash.h"
#include "log.h"
#include "net.h"
#include "proto.h"
#include "states.h"

#endif
