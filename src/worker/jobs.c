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

// jobs run as nobody, which only root can switch to; without root they run as us
static bool drop_privileges = false;
static uid_t job_uid;
static gid_t job_gid;

// at startup, before any fork (getpwnam isn't safe in a child); false if we're root and nobody is missing
bool jobs_init_user(void) {
	if (geteuid() != 0) {
		log_line("WARNING: not running as root, so jobs run as this user without privilege-dropping (no chown to nobody, no setuid). Start the worker with sudo to isolate them.");
		return true;
	}

	struct passwd *pw = getpwnam("nobody");
	if (pw == NULL) {
		log_line("Error: running as root, but there is no 'nobody' user to run jobs as.");
		return false;
	}
	job_uid = pw->pw_uid;
	job_gid = pw->pw_gid;
	drop_privileges = true;
	log_line("Jobs will run as nobody (uid %u).", (unsigned)job_uid);
	return true;
}

// in the child: the reason goes to the job's output.log, and 126 is the shell's "could not be started"
static void child_fail(const char *what) {
	fprintf(stderr, "Job setup failed: %s: %s\n", what, strerror(errno));
	_exit(126);
}

// in the child, inside the job folder: the folder and everything in it (the program, output.log)
// must belong to nobody, or the job can't create files there
static bool chown_folder(void) {
	if (chown(".", job_uid, job_gid) < 0)
		return false;

	DIR *d = opendir(".");
	if (d == NULL)
		return false;
	bool ok = true;
	for (;;) {
		struct dirent *e = readdir(d);
		if (e == NULL)
			break;
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;
		// lchown, so a symlink is changed itself and never followed
		if (lchown(e->d_name, job_uid, job_gid) < 0)
			ok = false;
	}
	closedir(d);
	return ok;
}

// sets the soft limit, and the hard limit too unless keep_hard
static bool set_limit(int resource, rlim_t value, bool keep_hard) {
	struct rlimit rl;

	if (getrlimit(resource, &rl) < 0)
		return false;
	rl.rlim_cur = value;
	if (!keep_hard)
		rl.rlim_max = value;
	return setrlimit(resource, &rl) == 0;
}

// runs in the child after fork(); never returns
static void run_child(struct job *j, const char *dir, int out_fd, int sched_fd) {
	// its own process group, so killing the group also kills anything the job starts
	setpgid(0, 0);

	// the job must not read our terminal, and its output goes to output.log
	int null_fd = open("/dev/null", O_RDONLY);
	if (null_fd < 0 || dup2(null_fd, STDIN_FILENO) < 0 || dup2(out_fd, STDOUT_FILENO) < 0 || dup2(out_fd, STDERR_FILENO) < 0)
		_exit(126);
	close(null_fd);
	close(out_fd);
	close(sched_fd);

	// the spec's five steps, in its order
	if (chdir(dir) < 0)
		child_fail("cannot enter the job folder");
	if (drop_privileges) {
		if (!chown_folder())
			child_fail("cannot give the job folder to nobody");
		// setgroups first, or the job keeps root's supplementary groups
		if (setgroups(1, &job_gid) < 0 || setgid(job_gid) < 0 || setuid(job_uid) < 0)
			child_fail("cannot switch to the nobody user");
	}
	// only the soft limit, which sends SIGXCPU; the worker's wall-clock kill backs it up
	if (!set_limit(RLIMIT_CPU, (rlim_t)j->time_s, true))
		child_fail("cannot limit CPU time");
	// a backstop above -ram: at exactly -ram, allocations would fail before the worker's memory check could see the job reach it
	if (!set_limit(RLIMIT_AS, (rlim_t)j->ram_mb * JOB_AS_MULTIPLE * 1024 * 1024, false))
		child_fail("cannot limit memory");
	if (!set_limit(RLIMIT_NPROC, JOB_MAX_PROCESSES, false))
		child_fail("cannot limit processes");

	char prog[NAME_MAX + 3];
	snprintf(prog, sizeof(prog), "%s%s", j->transferred ? "./" : "", j->name);
	char *argv[2];
	argv[0] = j->name;
	argv[1] = NULL;
	execvp(prog, argv);
	// still here: the program wasn't found or couldn't run; 127 is the shell's "command not found"
	_exit(127);
}

static void send_done(int sched_fd, int id, bool completed, const char *diagnosis, uint64_t peak_kb, uint64_t page_faults, uint64_t cpu_ms) {
	struct buf b;

	buf_init(&b);
	buf_put_u32(&b, (uint32_t)id);
	buf_put_u32(&b, completed);
	buf_put_str(&b, diagnosis);
	buf_put_u64(&b, peak_kb);
	buf_put_u64(&b, page_faults);
	buf_put_u64(&b, cpu_ms);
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

static void fail_job(int sched_fd, struct job *j, const char *reason) {
	prompt_hide();
	log_line("Error: job %d failed before it started: %s", j->id, reason);
	send_done(sched_fd, j->id, false, reason, 0, 0, 0);
	if (j->receiving)
		close(j->file_fd);
	char dir[64];
	snprintf(dir, sizeof(dir), "/tmp/osn_job_%d", j->id);
	remove_tree(dir);
	j->used = false;
}

static bool start_job(struct job *j, int sched_fd) {
	char dir[64];
	snprintf(dir, sizeof(dir), "/tmp/osn_job_%d", j->id);

	char out_path[96];
	snprintf(out_path, sizeof(out_path), "%s/output.log", dir);
	// O_CLOEXEC: jobs started later must not inherit this job's files
	int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (out_fd < 0) {
		log_line("Error: cannot create %s: %s", out_path, strerror(errno));
		return false;
	}
	int log_fd = open(out_path, O_RDONLY | O_CLOEXEC);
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
		run_child(j, dir, out_fd, sched_fd);
	}

	// the child does this too: whichever runs first, the group exists before we could kill it
	setpgid(pid, pid);
	close(out_fd);
	j->pid = pid;
	j->started_ms = now_ms();
	j->log_fd = log_fd;
	log_line("Job %d started: %s (pid %d)", j->id, j->name, (int)pid);
	return true;
}

static void file_done(int sched_fd, struct job *j) {
	prompt_hide();
	close(j->file_fd);
	j->receiving = false;

	BYTE digest[SHA256_BLOCK_SIZE];
	char got[HASH_HEX_LEN + 1];
	sha256_final(&j->sha, digest);
	hash_hex(digest, got);
	if (strcmp(got, j->hash) != 0) {
		fail_job(sched_fd, j, "The program file arrived damaged");
		return;
	}

	log_line("Job %d: received %s (%llu bytes, sha256 %.8s...)", j->id, j->name, (unsigned long long)j->size, j->hash);
	if (!start_job(j, sched_fd))
		fail_job(sched_fd, j, "The worker could not start the job");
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
	uint64_t size = reader_u64(&r);
	reader_u32(&r); // todo (13): whether we already have the file
	uint32_t ram_mb = reader_u32(&r);
	uint32_t time_s = reader_u32(&r);
	// a '/' in the name would let the program land outside its job folder
	if (r.failed || id == 0 || id > INT_MAX || name[0] == '\0' || strchr(name, '/') != NULL || ram_mb > INT_MAX || time_s > INT_MAX)
		return false;

	log_line("Job %u ASSIGNED, forking...", id);
	struct job *j = NULL;
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		if (!jobs[i].used) {
			j = &jobs[i];
			break;
		}
	}
	if (j == NULL) {
		log_line("Error: cannot run job %u: already running %d jobs", id, WORKER_MAX_JOBS);
		send_done(sched_fd, (int)id, false, "The worker is already running too many jobs", 0, 0, 0);
		return true;
	}

	memset(j, 0, sizeof(*j));
	j->id = (int)id;
	strcpy(j->name, name);
	j->ram_mb = (int)ram_mb;
	j->time_s = (int)time_s;
	j->used = true;

	char dir[64];
	if (!make_job_dir(j->id, dir, sizeof(dir))) {
		fail_job(sched_fd, j, "The worker could not create the job folder");
		return true;
	}
	if (hash[0] == '\0') {
		if (!start_job(j, sched_fd))
			fail_job(sched_fd, j, "The worker could not start the job");
		return true;
	}

	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
	if (fd < 0) {
		fail_job(sched_fd, j, "The worker could not save the program file");
		return true;
	}
	j->transferred = true;
	j->receiving = true;
	j->file_fd = fd;
	j->size = size;
	strcpy(j->hash, hash);
	sha256_init(&j->sha);
	if (size == 0)
		file_done(sched_fd, j);
	return true;
}

bool jobs_file(int sched_fd, const uint8_t *payload, size_t len) {
	struct reader r;
	const uint8_t *data;

	reader_init(&r, payload, len);
	uint32_t id = reader_u32(&r);
	size_t n = reader_bytes(&r, &data);
	if (r.failed)
		return false;

	struct job *j = NULL;
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		if (jobs[i].used && jobs[i].receiving && (uint32_t)jobs[i].id == id) {
			j = &jobs[i];
			break;
		}
	}
	if (j == NULL)
		return true;

	if (j->received + n > j->size) {
		fail_job(sched_fd, j, "The program file was bigger than announced");
		return true;
	}
	if (write_all(j->file_fd, data, n) < 0) {
		fail_job(sched_fd, j, "The worker could not save the program file");
		return true;
	}
	sha256_update(&j->sha, data, n);
	j->received += n;
	if (j->received == j->size)
		file_done(sched_fd, j);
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
		break;
	}
	// any other signal: the OS's own description, e.g. "Alarm clock"
	const char *text = strsignal(sig);
	if (text == NULL)
		return "unknown signal";
	return text;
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
		// a shell exits with 128 + the signal that killed its last command
		else if (code > 128 && code < 128 + 32)
			snprintf(out, size, "Exited with code %d (usually: a command it ran was killed by signal %d, %s)", code, code - 128, signal_desc(code - 128));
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

// kills the job's whole process group; the worker knows why, so that's reported instead of the signal
static void kill_job(struct job *j, const char *reason) {
	snprintf(j->kill_reason, sizeof(j->kill_reason), "%s", reason);
	prompt_hide();
	log_line("Job %d: %s, killing it.", j->id, reason);
	kill(-j->pid, SIGKILL);
	prompt_restore();
}

// RLIMIT_AS is only a backstop (and macOS ignores it), so the worker watches the job's resident memory itself
static bool over_memory(const struct job *j) {
	uint64_t resident;
#ifdef __APPLE__
	struct proc_taskinfo ti;
	if (proc_pidinfo(j->pid, PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) != (int)sizeof(ti))
		return false;
	resident = ti.pti_resident_size;
#else
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/statm", (int)j->pid);
	FILE *f = fopen(path, "r");
	if (f == NULL)
		return false;
	// the resident size is the second field, in pages
	unsigned long long size_pages;
	unsigned long long resident_pages;
	int n = fscanf(f, "%llu %llu", &size_pages, &resident_pages);
	fclose(f);
	if (n != 2)
		return false;
	resident = resident_pages * (unsigned long long)sysconf(_SC_PAGESIZE);
#endif
	return resident > (uint64_t)j->ram_mb * 1024 * 1024;
}

static void check_limits(struct job *j) {
	// already killed, waiting to be reaped
	if (j->kill_reason[0] != '\0')
		return;

	char reason[64];
	if (now_ms() - j->started_ms >= (long)j->time_s * 1000) {
		snprintf(reason, sizeof(reason), "Wall-clock timeout exceeded (%ds limit)", j->time_s);
		kill_job(j, reason);
		return;
	}
	if (over_memory(j)) {
		snprintf(reason, sizeof(reason), "Memory limit exceeded (%dMB limit)", j->ram_mb);
		kill_job(j, reason);
	}
}

// the final figures, from the rusage of the reaped job: the OS's exact count for its process and the
// children it waited for. The heartbeats measured the whole group, so whichever is higher wins
static void final_usage(struct job *j, const struct rusage *ru) {
	uint64_t peak_kb = (uint64_t)ru->ru_maxrss;
#ifdef __APPLE__
	// ru_maxrss is in bytes on macOS and in kB on Linux
	peak_kb /= 1024;
#endif
	uint64_t cpu_ms = (uint64_t)ru->ru_utime.tv_sec * 1000 + (uint64_t)ru->ru_utime.tv_usec / 1000 + (uint64_t)ru->ru_stime.tv_sec * 1000 + (uint64_t)ru->ru_stime.tv_usec / 1000;
	uint64_t page_faults = (uint64_t)ru->ru_minflt + (uint64_t)ru->ru_majflt;

	if (peak_kb > j->peak_kb)
		j->peak_kb = peak_kb;
	if (cpu_ms > j->cpu_ms)
		j->cpu_ms = cpu_ms;
	if (page_faults > j->page_faults)
		j->page_faults = page_faults;
}

void jobs_check(int sched_fd) {
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		struct job *j = &jobs[i];
		if (!j->used || j->receiving)
			continue;

		send_output(sched_fd, j);
		check_limits(j);

		int status;
		struct rusage ru;
		pid_t r = wait4(j->pid, &status, WNOHANG, &ru);
		if (r == 0)
			continue;
		// whatever the job started and left running dies with it; while such leftovers exist,
		// they keep the job's pid as their group ID, so that pid can't belong to anyone else yet
		if (r == j->pid) {
			kill(-j->pid, SIGKILL);
			final_usage(j, &ru);
		}

		prompt_hide();
		char diagnosis[128];
		bool completed = false;
		if (r < 0) {
			log_line("Error: lost track of job %d: %s", j->id, strerror(errno));
			snprintf(diagnosis, sizeof(diagnosis), "The worker lost track of the job");
		} else if (j->kill_reason[0] != '\0' && WIFSIGNALED(status)) {
			snprintf(diagnosis, sizeof(diagnosis), "%s", j->kill_reason);
		} else {
			completed = diagnose(j, status, diagnosis, sizeof(diagnosis));
		}

		send_output(sched_fd, j);
		send_done(sched_fd, j->id, completed, diagnosis, j->peak_kb, j->page_faults, j->cpu_ms);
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

// the heartbeat's job part: the number of started jobs, then each one's figures (a job whose
// program file is still arriving has nothing to measure yet)
void jobs_put_usage(struct buf *b) {
	usage_scan(jobs, WORKER_MAX_JOBS);

	uint32_t n = 0;
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		if (jobs[i].used && !jobs[i].receiving && jobs[i].pid > 0)
			n++;
	}
	buf_put_u32(b, n);
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		struct job *j = &jobs[i];
		if (!j->used || j->receiving || j->pid <= 0)
			continue;
		buf_put_u32(b, (uint32_t)j->id);
		buf_put_u64(b, j->rss_kb);
		buf_put_u64(b, j->page_faults);
		buf_put_u64(b, j->cpu_ms);
	}
}

// the jobs we still have to finish, including those whose program file is still arriving
int jobs_active(void) {
	int n = 0;
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		if (jobs[i].used)
			n++;
	}
	return n;
}

// kills and reaps the job (or drops its half-received program), deletes its folder and forgets it
static void stop_job(struct job *j) {
	if (j->receiving)
		close(j->file_fd);
	// pid is 0 while the program file is still arriving, and kill(0, ...) would hit our whole process group
	if (j->pid > 0) {
		kill(-j->pid, SIGKILL);
		struct rusage ru;
		memset(&ru, 0, sizeof(ru));
		// SIGKILL can't be caught or ignored, so this doesn't wait long
		while (wait4(j->pid, NULL, 0, &ru) < 0 && errno == EINTR)
			continue;
		final_usage(j, &ru);
		close(j->log_fd);
	}

	char dir[64];
	snprintf(dir, sizeof(dir), "/tmp/osn_job_%d", j->id);
	if (!remove_tree(dir))
		log_line("Error: cannot remove %s: %s", dir, strerror(errno));
	j->used = false;
}

// the connection to the scheduler is gone (or we were told to quit); once we count as DEAD, it runs these jobs again elsewhere
void jobs_kill_all(void) {
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		if (jobs[i].used) {
			stop_job(&jobs[i]);
			log_line("Job %d stopped: killed and cleaned up", jobs[i].id);
		}
	}
}

// JOB_KILL: the scheduler wants a job stopped; returns false if the payload doesn't parse
bool jobs_kill(int sched_fd, const uint8_t *payload, size_t len) {
	struct reader r;

	reader_init(&r, payload, len);
	uint32_t id = reader_u32(&r);
	uint32_t reason = reader_u32(&r);
	if (r.failed || (reason != KILL_CANCEL && reason != KILL_PREEMPT))
		return false;

	struct job *j = NULL;
	for (int i = 0; i < WORKER_MAX_JOBS; i++) {
		if (jobs[i].used && (uint32_t)jobs[i].id == id)
			j = &jobs[i];
	}
	// it already ended, and the JOB_DONE we sent tells the scheduler as much
	if (j == NULL)
		return true;

	const char *why = "Cancelled";
	if (reason == KILL_PREEMPT)
		why = "Preempted";
	stop_job(j);
	log_line("Job %u %s: killed and cleaned up.", id, reason == KILL_PREEMPT ? "preempted" : "cancelled");
	// confirms the kill, so the scheduler frees its cores and RAM
	send_done(sched_fd, (int)id, false, why, j->peak_kb, j->page_faults, j->cpu_ms);
	return true;
}
