#include "scheduler.h"

bool transfer_open(struct job *j, char hash[HASH_HEX_LEN + 1], uint64_t *size, char *err, size_t err_size) {
	int fd = open(j->path, O_RDONLY);
	if (fd < 0) {
		snprintf(err, err_size, "The scheduler cannot read the program: %s", strerror(errno));
		return false;
	}

	SHA256_CTX ctx;
	sha256_init(&ctx);
	uint64_t total = 0;
	uint8_t chunk[65536];
	for (;;) {
		ssize_t n = read(fd, chunk, sizeof(chunk));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			snprintf(err, err_size, "The scheduler cannot read the program: %s", strerror(errno));
			close(fd);
			return false;
		}
		if (n == 0)
			break;
		sha256_update(&ctx, chunk, (size_t)n);
		total += (uint64_t)n;
	}

	BYTE digest[SHA256_BLOCK_SIZE];
	sha256_final(&ctx, digest);
	hash_hex(digest, hash);
	*size = total;

	if (total == 0) {
		close(fd);
		return true;
	}
	if (lseek(fd, 0, SEEK_SET) < 0) {
		snprintf(err, err_size, "The scheduler cannot read the program: %s", strerror(errno));
		close(fd);
		return false;
	}
	j->file_fd = fd;
	j->file_left = total;
	j->sending = true;
	return true;
}

void transfer_stop(struct job *j) {
	if (!j->sending)
		return;
	close(j->file_fd);
	j->sending = false;
}

static void send_chunk(struct job *j, struct worker *w) {
	static uint8_t chunk[FILE_CHUNK];

	size_t want = FILE_CHUNK;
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
		conn_send(w->conn, MSG_JOB_FILE, b.data, b.len);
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
