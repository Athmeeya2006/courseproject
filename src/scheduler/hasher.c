#include "scheduler.h"

// hashing a big file takes seconds, so a child process does it and the poll loop never waits for it
struct hasher {
	bool used;
	int job_id;
	pid_t pid;
	int fd;          // read end of the pipe the child writes its result to
	uint8_t out[96]; // the result so far: str hash, u64 size
	size_t out_len;
};

static struct hasher hashers[HASHERS_MAX];

// runs in the child after fork(); never returns
static void hash_child(const char *path, int out_fd) {
	// the child has a copy of every client and worker socket; without this, a connection
	// the scheduler closes would stay open for the peer until the child exits
	for (int i = 0; i < MAX_CONNECTIONS; i++) {
		if (conns[i].used)
			close(conns[i].fd);
	}

	int fd = open(path, O_RDONLY);
	if (fd < 0)
		_exit(1);

	SHA256_CTX ctx;
	sha256_init(&ctx);
	uint64_t total = 0;
	uint8_t chunk[65536];
	for (;;) {
		ssize_t n = read(fd, chunk, sizeof(chunk));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			_exit(1);
		if (n == 0)
			break;
		sha256_update(&ctx, chunk, (size_t)n);
		total += (uint64_t)n;
	}

	BYTE digest[SHA256_BLOCK_SIZE];
	char hex[HASH_HEX_LEN + 1];
	sha256_final(&ctx, digest);
	hash_hex(digest, hex);

	struct buf b;
	buf_init(&b);
	buf_put_str(&b, hex);
	buf_put_u64(&b, total);
	if (b.failed || write_all(out_fd, b.data, b.len) < 0)
		_exit(1);
	_exit(0);
}

static void start_one(struct hasher *h, struct job *j) {
	char err[128];

	struct stat st;
	if (stat(j->path, &st) < 0) {
		snprintf(err, sizeof(err), "The scheduler cannot read the program: %s", strerror(errno));
		job_fail(j, err);
		return;
	}

	int fds[2];
	if (pipe(fds) < 0) {
		snprintf(err, sizeof(err), "The scheduler could not hash the program: %s", strerror(errno));
		job_fail(j, err);
		return;
	}
	pid_t pid = fork();
	if (pid < 0) {
		snprintf(err, sizeof(err), "The scheduler could not hash the program: %s", strerror(errno));
		close(fds[0]);
		close(fds[1]);
		job_fail(j, err);
		return;
	}
	if (pid == 0) {
		close(fds[0]);
		hash_child(j->path, fds[1]);
	}

	close(fds[1]);
	h->used = true;
	h->job_id = j->id;
	h->pid = pid;
	h->fd = fds[0];
	h->out_len = 0;
	j->hashing = true;
	j->mtime = st.st_mtime;
	log_line("Job %d: hashing %s (%lld bytes) in process %d", j->id, j->path, (long long)st.st_size, (int)pid);
}

// starts a hasher for each QUEUED program file without a hash, oldest first, while there are free slots
void hasher_start(void) {
	for (int id = 1; id <= jobs_total(); id++) {
		struct job *j = job_find(id);
		if (j->state != JOB_QUEUED || j->hashing || j->hash[0] != '\0' || strchr(j->path, '/') == NULL)
			continue;

		struct hasher *h = NULL;
		for (int i = 0; i < HASHERS_MAX; i++) {
			if (!hashers[i].used) {
				h = &hashers[i];
				break;
			}
		}
		if (h == NULL)
			return;
		start_one(h, j);
	}
}

// adds the pipe of every running hasher; returns how many
int hasher_pollfds(struct pollfd *pfds) {
	int n = 0;

	for (int i = 0; i < HASHERS_MAX; i++) {
		if (hashers[i].used) {
			pfds[n].fd = hashers[i].fd;
			pfds[n].events = POLLIN;
			pfds[n].revents = 0;
			n++;
		}
	}
	return n;
}

static void finish(struct hasher *h) {
	close(h->fd);
	int status = 0;
	// the pipe closes when the child exits, so this returns at once
	while (waitpid(h->pid, &status, 0) < 0 && errno == EINTR)
		continue;
	h->used = false;

	struct job *j = job_find(h->job_id);
	j->hashing = false;
	if (j->state != JOB_QUEUED)
		return;

	struct reader r;
	char hash[HASH_HEX_LEN + 1];
	reader_init(&r, h->out, h->out_len);
	reader_str(&r, hash, sizeof(hash));
	uint64_t size = reader_u64(&r);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || r.failed || strlen(hash) != HASH_HEX_LEN) {
		job_fail(j, "The scheduler cannot read the program");
		return;
	}

	strcpy(j->hash, hash);
	j->size = size;
	log_line("Job %d: hashed %s (%llu bytes, sha256 %.8s...)", j->id, j->path, (unsigned long long)size, hash);
	schedule_soon();
}

// reads what the hashers wrote; pfds are the entries hasher_pollfds filled in
void hasher_read(const struct pollfd *pfds, int n) {
	for (int k = 0; k < n; k++) {
		if (pfds[k].revents == 0)
			continue;

		struct hasher *h = NULL;
		for (int i = 0; i < HASHERS_MAX; i++) {
			if (hashers[i].used && hashers[i].fd == pfds[k].fd)
				h = &hashers[i];
		}
		if (h == NULL)
			continue;

		ssize_t got = read(h->fd, h->out + h->out_len, sizeof(h->out) - h->out_len);
		if (got < 0 && errno == EINTR)
			continue;
		if (got > 0) {
			h->out_len += (size_t)got;
			continue;
		}
		// end of the pipe: the child is done
		finish(h);
	}
}

// the file still has the size and modification time it had when it was hashed
bool hasher_unchanged(const struct job *j) {
	struct stat st;
	return stat(j->path, &st) == 0 && (uint64_t)st.st_size == j->size && st.st_mtime == j->mtime;
}

// a PATH command is always ready; a program file once it's hashed and unchanged since
bool hasher_ready(struct job *j) {
	if (strchr(j->path, '/') == NULL)
		return true;
	if (j->hash[0] == '\0')
		return false;

	if (hasher_unchanged(j))
		return true;
	// a file that's gone fails when the hasher can't open it
	log_line("Job %d: %s changed since it was hashed, hashing it again", j->id, j->path);
	j->hash[0] = '\0';
	return false;
}
