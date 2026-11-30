#include "scheduler.h"

struct conn conns[MAX_CONNECTIONS];

void conn_accept(int listen_fd) {
	struct sockaddr_in addr;
	socklen_t addr_len = sizeof(addr);

	int fd = accept(listen_fd, (struct sockaddr *)&addr, &addr_len);
	if (fd < 0)
		return;

	char ip[INET_ADDRSTRLEN] = "?";
	inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));

	struct conn *c = NULL;
	for (int i = 0; i < MAX_CONNECTIONS; i++) {
		if (!conns[i].used) {
			c = &conns[i];
			break;
		}
	}
	if (c == NULL) {
		log_line("Refusing connection from %s: all %d connection slots are in use", ip, MAX_CONNECTIONS);
		close(fd);
		return;
	}

	// one slow peer must never block the whole scheduler
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
		log_line("Error: cannot make the connection from %s non-blocking: %s", ip, strerror(errno));
		close(fd);
		return;
	}

	memset(c, 0, sizeof(*c));
	c->used = true;
	c->fd = fd;
	c->kind = CONN_NEW;
	strcpy(c->ip, ip);
	buf_init(&c->in);
	buf_init(&c->out);
}

static void drop_front(struct buf *b, size_t n) {
	if (n == 0)
		return;
	memmove(b->data, b->data + n, b->len - n);
	b->len -= n;
}

void conn_read(struct conn *c) {
	uint8_t chunk[65536];

	ssize_t n = read(c->fd, chunk, sizeof(chunk));
	if (n < 0) {
		// EWOULDBLOCK is the same value as EAGAIN on Linux and macOS
		if (errno == EAGAIN || errno == EINTR)
			return;
		conn_close(c);
		return;
	}
	if (n == 0) {
		conn_close(c);
		return;
	}

	buf_put_raw(&c->in, chunk, (size_t)n);
	if (c->in.failed) {
		log_line("Error: out of memory reading from %s", c->ip);
		conn_close(c);
		return;
	}

	size_t done = 0;
	while (c->in.len - done >= MSG_HEADER_SIZE) {
		struct reader hdr;
		reader_init(&hdr, c->in.data + done, MSG_HEADER_SIZE);
		uint32_t type = reader_u32(&hdr);
		uint32_t len = reader_u32(&hdr);

		if (len > MSG_MAX_PAYLOAD) {
			log_line("Closing connection from %s: message of %u bytes is over the limit", c->ip, len);
			conn_close(c);
			return;
		}
		if (c->in.len - done - MSG_HEADER_SIZE < len)
			break;

		struct reader body;
		reader_init(&body, c->in.data + done + MSG_HEADER_SIZE, len);
		done += MSG_HEADER_SIZE + len;

		handle_message(c, type, &body);
		if (!c->used)
			return;
	}

	drop_front(&c->in, done);
}

void conn_write(struct conn *c) {
	ssize_t n = write(c->fd, c->out.data, c->out.len);
	if (n < 0) {
		if (errno == EAGAIN || errno == EINTR)
			return;
		conn_close(c);
		return;
	}
	drop_front(&c->out, (size_t)n);
}

// queues one message; the main loop sends it when the socket has room
bool conn_send(struct conn *c, uint32_t type, const void *payload, size_t len) {
	if (len > MSG_MAX_PAYLOAD) {
		log_line("Error: not sending a %zu byte message to %s, it is over the limit", len, c->ip);
		return false;
	}
	if (c->out.len + MSG_HEADER_SIZE + len > SEND_QUEUE_MAX) {
		log_line("Closing connection from %s: it stopped reading", c->ip);
		conn_close(c);
		return false;
	}

	buf_put_u32(&c->out, type);
	buf_put_u32(&c->out, (uint32_t)len);
	buf_put_raw(&c->out, payload, len);
	if (c->out.failed) {
		log_line("Error: out of memory sending to %s", c->ip);
		conn_close(c);
		return false;
	}
	return true;
}

void conn_event(const char *user, const char *fmt, ...) {
	char text[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);

	struct buf b;
	buf_init(&b);
	buf_put_str(&b, text);
	if (b.failed) {
		log_line("Error: out of memory building an event for '%s'", user);
		buf_free(&b);
		return;
	}
	for (int i = 0; i < MAX_CONNECTIONS; i++) {
		if (conns[i].used && conns[i].kind == CONN_CLIENT && strcmp(conns[i].user, user) == 0)
			conn_send(&conns[i], MSG_EVENT, b.data, b.len);
	}
	buf_free(&b);
}

void conn_close(struct conn *c) {
	if (c->kind == CONN_CLIENT)
		log_line("Client '%s' disconnected", c->user);
	if (c->kind == CONN_WORKER) {
		// todo (4C): SUSPECTED, then DEAD, on the heartbeat timeline
		log_line("Worker %d disconnected", c->worker->id);
		c->worker->conn = NULL;
	}

	close(c->fd);
	buf_free(&c->in);
	buf_free(&c->out);
	memset(c, 0, sizeof(*c));
}
