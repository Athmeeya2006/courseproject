#ifndef SCHEDULER_CONN_H
#define SCHEDULER_CONN_H

enum conn_kind {
	CONN_NEW, // connected, hasn't said who it is yet
	CONN_CLIENT,
	CONN_WORKER,
};

struct conn {
	bool used;
	int fd;
	enum conn_kind kind;
	char ip[INET_ADDRSTRLEN];
	char user[USERNAME_MAX_LEN + 1]; // clients only
	int following;                   // clients only: the job whose logs it follows (logs -f), 0 for none
	struct worker *worker;           // workers only
	struct buf in;                   // received bytes not handled yet
	struct buf out;                  // queued bytes not sent yet
};

extern struct conn conns[MAX_CONNECTIONS];

void conn_accept(int listen_fd);
void conn_read(struct conn *c);
void conn_write(struct conn *c);
bool conn_send(struct conn *c, uint32_t type, const void *payload, size_t len);
void conn_event(const char *user, const char *fmt, ...);
void conn_close(struct conn *c);

#endif
