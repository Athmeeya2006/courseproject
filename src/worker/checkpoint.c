#include "worker.h"

// the checkpoint a CHECKPOINT_DATA brought; the scheduler sends it right before that job's JOB_ASSIGN, so one is enough
static int pending_job = 0;
static uint32_t pending_seq;
static uint8_t pending_data[CHECKPOINT_MAX];
static size_t pending_len;

// CHECKPOINT_DATA; returns false if the payload doesn't parse
bool checkpoint_receive(const uint8_t *payload, size_t len) {
	struct reader r;
	const uint8_t *data;

	reader_init(&r, payload, len);
	uint32_t id = reader_u32(&r);
	uint32_t seq = reader_u32(&r);
	size_t n = reader_bytes(&r, &data);
	if (r.failed || id == 0 || id > INT_MAX || n > CHECKPOINT_MAX)
		return false;

	if (n > 0)
		memcpy(pending_data, data, n);
	pending_len = n;
	pending_seq = seq;
	pending_job = (int)id;
	return true;
}

// before the job starts: a checkpoint that came for it becomes $OSN_CHECKPOINT_DIR/state, to resume from
bool checkpoint_place(struct job *j) {
	if (pending_job != j->id) {
		pending_job = 0;
		return true;
	}
	pending_job = 0;

	char path[96];
	snprintf(path, sizeof(path), "/tmp/osn_job_%d/checkpoint/state", j->id);
	// the folder was just made empty, so there is no old file or link to meet
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0) {
		log_line("Error: cannot create %s: %s", path, strerror(errno));
		return false;
	}
	int rc = write_all(fd, pending_data, pending_len);
	// its time is remembered, so this same checkpoint isn't sent straight back as a new one
	struct stat st;
	if (rc == 0 && fstat(fd, &st) == 0)
		j->checkpoint_mtime = mtime_ns(&st);
	close(fd);
	if (rc < 0) {
		log_line("Error: cannot write %s: %s", path, strerror(errno));
		return false;
	}
	log_line("Job %d: resuming from checkpoint #%u (%zu bytes)", j->id, pending_seq, pending_len);
	return true;
}

// the job's OSN_CHECKPOINT_DIR; the child gives it to nobody along with the rest of the job folder
bool checkpoint_make_dir(int job_id) {
	char dir[64];
	snprintf(dir, sizeof(dir), "/tmp/osn_job_%d/checkpoint", job_id);
	if (mkdir(dir, 0755) < 0) {
		log_line("Error: cannot create %s: %s", dir, strerror(errno));
		return false;
	}
	return true;
}

// the worker runs as root and the job doesn't, so state must be a regular file the job owns:
// a link to someone else's file is never read
static void send_state(int sched_fd, const struct job *j, uid_t owner, const char *path) {
	struct stat st;

	// O_NONBLOCK: a FIFO called state can't make the open hang
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		log_line("Job %d: cannot read its checkpoint: %s", j->id, strerror(errno));
		return;
	}
	// fstat: what we opened, which may not be what lstat saw
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != owner || st.st_nlink != 1) {
		log_line("Job %d: ignoring its checkpoint: not a regular file of its own", j->id);
		close(fd);
		return;
	}
	if (st.st_size > CHECKPOINT_MAX) {
		log_line("Job %d: checkpoint not sent: %lld bytes, over the %d byte limit", j->id, (long long)st.st_size, CHECKPOINT_MAX);
		close(fd);
		return;
	}

	static uint8_t data[CHECKPOINT_MAX];
	size_t n = (size_t)st.st_size;
	int rc = read_all(fd, data, n);
	close(fd);
	if (rc < 0) {
		log_line("Job %d: cannot read its checkpoint", j->id);
		return;
	}

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)j->id);
	buf_put_bytes(&b, data, n);
	buf_send(sched_fd, MSG_CHECKPOINT, &b);
	buf_free(&b);
	log_line("Job %d: sent a checkpoint (%zu bytes)", j->id, n);
}

// sends the job's state file if it changed since the last one sent
void checkpoint_send(int sched_fd, struct job *j, uid_t owner) {
	char path[96];
	snprintf(path, sizeof(path), "/tmp/osn_job_%d/checkpoint/state", j->id);

	struct stat st;
	if (lstat(path, &st) < 0 || mtime_ns(&st) == j->checkpoint_mtime)
		return;
	j->checkpoint_mtime = mtime_ns(&st);

	prompt_hide();
	send_state(sched_fd, j, owner, path);
	prompt_restore();
}
