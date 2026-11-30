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

#define LISTEN_BACKLOG   64
#define MAX_CONNECTIONS  128                  // scheduler's connection table
#define MAX_WORKERS      128                  // scheduler's worker table; when full, the oldest DEAD record is reused
#define FIRST_WORKER_ID  1001                 // like the spec's examples; IDs are never reused
#define SEND_QUEUE_MAX   (4u * 1024u * 1024u) // a peer with more than this unsent gets disconnected
#define USERNAME_MAX_LEN 31
#define JOB_QUEUE_MAX    1024 // QUEUED jobs; a submit past this gets QUEUE_FULL
#define PRIO_HIGHEST     1
#define PRIO_LOWEST      3
#define TICK_MS          1000 // the scheduler runs a scheduling pass at least this often
#define AGING_SECONDS    10   // each this many seconds in the queue improves a job's priority by 1 (PRIORITY)
#define WORKER_MAX_JOBS  64   // jobs one worker runs at once
#define WORKER_TICK_MS   500  // how often the worker checks on its jobs
#define HASH_HEX_LEN     64   // a SHA-256 written as hex
#define OUTPUT_KEEP      (64 * 1024)
#define FILE_CHUNK       (256 * 1024)
#define MSG_HEADER_SIZE  8               // u32 type + u32 length
#define MSG_MAX_PAYLOAD  (1024u * 1024u) // bigger data, like binaries, goes in chunks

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
