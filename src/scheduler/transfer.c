#include "scheduler.h"

// the file was hashed already (hasher.c); transfer_pump sends it a piece at a time
bool transfer_open(struct job *j, char *err, size_t err_size) {
	int fd = open(j->path, O_RDONLY);
	if (fd < 0) {
		snprintf(err, err_size, "The scheduler cannot read the program: %s", strerror(errno));
		return false;
	}

	if (j->size == 0) {
		close(fd);
		return true;
	}
	j->file_fd = fd;
	j->file_left = j->size;
	j->sending = true;
	return true;
}

void transfer_stop(struct job *j) {
	if (!j->sending)
		return;
	close(j->file_fd);
	j->sending = false;
}

// CACHE_MISS: the worker no longer has the program we told it it had, and waits for the whole file.
// The job stays RUNNING on the same attempt
void transfer_resend(struct job *j, struct worker *w) {
	char err[128];
	if (hasher_unchanged(j) && transfer_open(j, err, sizeof(err))) {
		log_line("Job %d: %s is no longer cached on Worker %d, sending it (%llu bytes, sha256 %.8s...)", j->id, j->path, w->id, (unsigned long long)j->size, j->hash);
		return;
	}
	// what we have now isn't what was hashed; once the worker drops the job, it's hashed again in the queue
	log_line("Job %d: %s is no longer cached on Worker %d, and it changed or can't be read since it was hashed; stopping the job", j->id, j->path, w->id);
	j->resend_failed = true;
	worker_kill_job(w, j->id, KILL_REQUEUE);
}

// the worker dropped the job transfer_resend couldn't send; it goes back to the queue without losing an attempt
void transfer_requeue(struct job *j, struct worker *w) {
	worker_release(w, j);
	j->state = JOB_QUEUED;
	j->attempts--;
	j->queued_ms = now_ms() - j->waited_ms;
	j->worker_id = 0;
	j->resend_failed = false;
	log_line("Job %d RUNNING -> QUEUED (its program changed or can't be read, so Worker %d couldn't get it again; attempt not counted)", j->id, w->id);
	conn_event(j->user, "Job %d moved back to QUEUED: its program changed or can't be read since it was submitted.", j->id);
	schedule_soon();
}

static void send_chunk(struct job *j, struct worker *w) {
	static uint8_t chunk[BINARY_CHUNK_SIZE];

	size_t want = BINARY_CHUNK_SIZE;
	if (j->file_left < want)
		want = (size_t)j->file_left;

	ssize_t n = read(j->file_fd, chunk, want);
	if (n < 0 && errno == EINTR)
		return;
	if (n <= 0) {
		log_line("Error: the program of job %d got shorter while it was being sent", j->id);
		transfer_stop(j);
		return;
	}

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)j->id);
	buf_put_bytes(&b, chunk, (size_t)n);
	if (!b.failed)
		conn_send(w->conn, MSG_BINARY_CHUNK, b.data, b.len);
	buf_free(&b);

	j->file_left -= (uint64_t)n;
	if (j->file_left == 0)
		transfer_stop(j);
}

void transfer_pump(void) {
	for (int id = 1; id <= jobs_total(); id++) {
		struct job *j = job_find(id);
		if (!j->sending)
			continue;

		struct worker *w = worker_find(j->worker_id);
		while (j->sending && w != NULL && w->conn != NULL && w->conn->out.len < SEND_QUEUE_MAX / 2)
			send_chunk(j, w);
		if (w == NULL || w->conn == NULL)
			transfer_stop(j);
	}
}
