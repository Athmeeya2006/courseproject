#include "scheduler.h"

static bool job_finished(const struct job *j) {
	return j->state == JOB_COMPLETED || j->state == JOB_FAILED || j->state == JOB_CANCELLED || j->state == JOB_FAILED_PERMANENT;
}

static void send_log_end(struct conn *c, int job_id, bool finished) {
	struct buf b;

	buf_init(&b);
	buf_put_u32(&b, (uint32_t)job_id);
	buf_put_u32(&b, finished);
	if (!b.failed)
		conn_send(c, MSG_LOG_END, b.data, b.len);
	buf_free(&b);
}

// logs <id> [-f]: the reply carries the output so far; with -f, new output follows as LOG_DATA until one LOG_END
void cmd_logs(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	uint32_t follow = reader_u32(r);
	if (r->failed) {
		log_line("Closing connection from client '%s': logs request doesn't parse", c->user);
		conn_close(c);
		return;
	}

	struct job *j = own_job(c, id);
	if (j == NULL)
		return;
	send_reply(c, REPLY_OK, &j->output);
	if (!follow)
		return;

	// the client follows one job at a time; a second one ends the first
	if (c->following != 0)
		send_log_end(c, c->following, false);
	c->following = 0;
	// a QUEUED job is followed until it ends, even through a requeue; a finished one ends right away
	if (job_finished(j)) {
		send_log_end(c, j->id, true);
		return;
	}
	c->following = j->id;
	log_line("Client '%s' following Job %d logs", c->user, j->id);
}

// Ctrl+C on the client
void cmd_logs_stop(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	if (r->failed) {
		log_line("Closing connection from client '%s': logs stop request doesn't parse", c->user);
		conn_close(c);
		return;
	}

	// the follow may have ended with the job already; its LOG_END is on the way
	if (c->following == 0 || (uint32_t)c->following != id)
		return;
	c->following = 0;
	log_line("Client '%s' stopped following Job %u logs", c->user, id);
	send_log_end(c, (int)id, false);
}

// new output of a job goes to everyone following it
void logs_forward(const struct job *j, const uint8_t *data, size_t len) {
	struct buf b;

	buf_init(&b);
	buf_put_u32(&b, (uint32_t)j->id);
	buf_put_bytes(&b, data, len);
	for (int i = 0; i < MAX_CONNECTIONS && !b.failed; i++) {
		if (conns[i].used && conns[i].kind == CONN_CLIENT && conns[i].following == j->id)
			conn_send(&conns[i], MSG_LOG_DATA, b.data, b.len);
	}
	buf_free(&b);
}

// the job reached a final state: every follow of it ends
void logs_job_ended(const struct job *j) {
	for (int i = 0; i < MAX_CONNECTIONS; i++) {
		if (conns[i].used && conns[i].kind == CONN_CLIENT && conns[i].following == j->id) {
			conns[i].following = 0;
			send_log_end(&conns[i], j->id, true);
		}
	}
}
