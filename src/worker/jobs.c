#include "worker.h"

static struct job jobs[WORKER_MAX_JOBS];

// removes a folder and everything in it
static bool remove_tree(const char *path) {
	DIR *d = opendir(path);
	if (d == NULL)
		return false;

	bool ok = true;
	for (;;) {
		struct dirent *e = readdir(d);
		if (e == NULL)
			break;
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;

		char child[PATH_MAX];
		snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
		struct stat st;
		// lstat, so a symlink is removed itself and never followed
		if (lstat(child, &st) < 0)
			ok = false;
		else if (S_ISDIR(st.st_mode))
			ok = remove_tree(child) && ok;
		else if (unlink(child) < 0)
			ok = false;
	}
	closedir(d);
	return ok && rmdir(path) == 0;
}

// a fresh, empty /tmp/osn_job_<id>; an old one (from a crash, or an earlier scheduler run) is deleted first
static bool make_job_dir(int id, char *dir, size_t dir_size) {
	snprintf(dir, dir_size, "/tmp/osn_job_%d", id);

	struct stat st;
	if (lstat(dir, &st) == 0) {
		bool removed;
		if (S_ISDIR(st.st_mode))
			removed = remove_tree(dir);
		else
			removed = unlink(dir) == 0;
		if (!removed) {
			log_line("Error: cannot remove the old %s: %s", dir, strerror(errno));
			return false;
		}
	}

	if (mkdir(dir, 0755) < 0) {
		log_line("Error: cannot create %s: %s", dir, strerror(errno));
		return false;
	}
	return true;
}

// runs in the child after fork(); never returns
static void run_child(const char *dir, char *name, int out_fd, int sched_fd) {
	// the job must not read our terminal, and its output goes to output.log
	int null_fd = open("/dev/null", O_RDONLY);
	if (null_fd < 0 || dup2(null_fd, STDIN_FILENO) < 0 || dup2(out_fd, STDOUT_FILENO) < 0 || dup2(out_fd, STDERR_FILENO) < 0)
		_exit(126);
	close(null_fd);
	close(out_fd);
	close(sched_fd);
	if (chdir(dir) < 0)
		_exit(126); // like the shell: found, but could not be started

	// todo (5A): chown the folder to nobody, drop privileges, set the rlimits
	char *argv[2];
	argv[0] = name;
	argv[1] = NULL;
	execvp(name, argv);
	// still here: the program wasn't found or couldn't run; 127 is the shell's "command not found"
	_exit(127);
}

static void send_done(int sched_fd, int id, bool completed, const char *diagnosis) {
	struct buf b;

	buf_init(&b);
	buf_put_u32(&b, (uint32_t)id);
	buf_put_u32(&b, completed);
	buf_put_str(&b, diagnosis);
	buf_send(sched_fd, MSG_JOB_DONE, &b);
	buf_free(&b);
}

static void send_output(int sched_fd, struct job *j) {
	uint8_t chunk[65536];

	for (;;) {
		ssize_t n = read(j->log_fd, chunk, sizeof(chunk));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return;

		struct buf b;
		buf_init(&b);
		buf_put_u32(&b, (uint32_t)j->id);
		buf_put_bytes(&b, chunk, (size_t)n);
		int rc = buf_send(sched_fd, MSG_JOB_OUTPUT, &b);
		buf_free(&b);
		if (rc < 0)
			return;
	}
}

static bool start_job(struct job *j, int sched_fd) {
	char dir[64];
	if (!make_job_dir(j->id, dir, sizeof(dir)))
		return false;

	char out_path[96];
	snprintf(out_path, sizeof(out_path), "%s/output.log", dir);
	int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out_fd < 0) {
		log_line("Error: cannot create %s: %s", out_path, strerror(errno));
		return false;
	}
	int log_fd = open(out_path, O_RDONLY);
	if (log_fd < 0) {
		log_line("Error: cannot open %s: %s", out_path, strerror(errno));
		close(out_fd);
		return false;
	}

	pid_t pid = fork();
	if (pid < 0) {
		log_line("Error: cannot start job %d: fork failed: %s", j->id, strerror(errno));
		close(out_fd);
		close(log_fd);
		return false;
	}
	if (pid == 0) {
		close(log_fd);
		run_child(dir, j->name, out_fd, sched_fd);
	}

	close(out_fd);
	j->pid = pid;
	j->log_fd = log_fd;
	j->used = true;
	log_line("Job %d started: %s (pid %d)", j->id, j->name, (int)pid);
	return true;
}

// returns false if the payload doesn't parse
bool jobs_assign(int sched_fd, const uint8_t *payload, size_t len) {
	struct reader r;
	char name[NAME_MAX + 1];
	char hash[HASH_HEX_LEN + 1];

	reader_init(&r, payload, len);
	uint32_t id = reader_u32(&r);
	reader_str(&r, name, sizeof(name));
	reader_str(&r, hash, sizeof(hash));
	reader_u64(&r); // todo (binary transfer): the file's size
	reader_u32(&r); // todo (13): whether we already have the file
	uint32_t ram_mb = reader_u32(&r);
	uint32_t time_s = reader_u32(&r);
	// a '/' in the name would let the program land outside its job folder
	if (r.failed || id == 0 || id > INT_MAX || name[0] == '\0' || strchr(name, '/') != NULL || ram_mb > INT_MAX || time_s > INT_MAX)
		return false;

	log_line("Job %u ASSIGNED, forking...", id);
	if (hash[0] != '\0') {
		log_line("Error: job %u needs its program file sent, which isn't supported yet", id); // todo (binary transfer)
		send_done(sched_fd, (int)id, false, "The worker could not receive the program file");
		return true;
	}

	struct job *j = NULL;
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		if (!jobs[i].used) {
			j = &jobs[i];
			break;
		}
	}
	if (j == NULL) {
		log_line("Error: cannot run job %u: already running %d jobs", id, WORKER_MAX_JOBS);
		send_done(sched_fd, (int)id, false, "The worker is already running too many jobs");
		return true;
	}

	memset(j, 0, sizeof(*j));
	j->id = (int)id;
	strcpy(j->name, name);
	j->ram_mb = (int)ram_mb;
	j->time_s = (int)time_s;
	if (!start_job(j, sched_fd))
		send_done(sched_fd, (int)id, false, "The worker could not start the job");
	return true;
}

static const char *signal_desc(int sig) {
	switch (sig) {
	case SIGSEGV:
		return "SIGSEGV - Segmentation Fault";
	case SIGFPE:
		return "SIGFPE - Floating Point Exception";
	case SIGKILL:
		return "SIGKILL - Killed";
	case SIGABRT:
		return "SIGABRT - Aborted";
	case SIGBUS:
		return "SIGBUS - Bus Error";
	case SIGILL:
		return "SIGILL - Illegal Instruction";
	case SIGTERM:
		return "SIGTERM - Terminated";
	case SIGINT:
		return "SIGINT - Interrupted";
	case SIGPIPE:
		return "SIGPIPE - Broken Pipe";
	default:
		return "unknown signal";
	}
}

static bool diagnose(const struct job *j, int status, char *out, size_t size) {
	if (WIFEXITED(status)) {
		int code = WEXITSTATUS(status);
		if (code == 0)
			snprintf(out, size, "Exited with code 0");
		else if (code == 127)
			snprintf(out, size, "Exited with code 127 (command not found)");
		else if (code == 126)
			snprintf(out, size, "Exited with code 126 (could not be started)");
		else
			snprintf(out, size, "Exited with code %d", code);
		return code == 0;
	}

	int sig = WTERMSIG(status);
	if (sig == SIGXCPU)
		snprintf(out, size, "Wall-clock timeout exceeded (%ds limit)", j->time_s);
	else
		snprintf(out, size, "Terminated by signal %d (%s)", sig, signal_desc(sig));
	return false;
}

void jobs_check(int sched_fd) {
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		struct job *j = &jobs[i];
		if (!j->used)
			continue;

		send_output(sched_fd, j);

		int status;
		pid_t r = waitpid(j->pid, &status, WNOHANG);
		if (r == 0)
			continue;

		prompt_hide();
		char diagnosis[128];
		bool completed = false;
		if (r < 0) {
			log_line("Error: lost track of job %d: %s", j->id, strerror(errno));
			snprintf(diagnosis, sizeof(diagnosis), "The worker lost track of the job");
		} else {
			completed = diagnose(j, status, diagnosis, sizeof(diagnosis));
		}

		send_output(sched_fd, j);
		send_done(sched_fd, j->id, completed, diagnosis);
		if (completed)
			log_line("Job %d RUNNING -> COMPLETED", j->id);
		else
			log_line("Job %d RUNNING -> FAILED (%s)", j->id, diagnosis);

		close(j->log_fd);
		char dir[64];
		snprintf(dir, sizeof(dir), "/tmp/osn_job_%d", j->id);
		if (!remove_tree(dir))
			log_line("Error: cannot remove %s: %s", dir, strerror(errno));
		j->used = false;
		prompt_restore();
	}
}
