#include "scheduler.h"

static bool pass_wanted = false;
static long last_pass_ms = 0;

// something changed (a submit, a new worker); run a pass as soon as the main loop gets there
void schedule_soon(void) {
	pass_wanted = true;
}

// how long poll() may wait before the next pass is due
int schedule_timeout_ms(void) {
	if (pass_wanted)
		return 0;
	long wait = last_pass_ms + TICK_MS - now_ms();
	if (wait < 0)
		return 0;
	return (int)wait;
}

static void age_jobs(long now) {
	for (int id = 1; id <= jobs_total(); id++) {
		struct job *j = job_find(id);
		if (j == NULL || j->state != JOB_QUEUED)
			continue;

		long waited_s = (now - j->queued_ms) / 1000;
		int eff = j->prio - (int)(waited_s / AGING_SECONDS);
		if (eff < PRIO_HIGHEST)
			eff = PRIO_HIGHEST;
		if (eff != j->eff_prio) {
			log_line("Job %d aged: priority %d -> %d", j->id, j->eff_prio, eff);
			j->eff_prio = eff;
		}
	}
}

// insertion sort by effective priority; it keeps the order of equal ones, so the older job stays first
static void sort_by_priority(struct job **queue, int n) {
	for (int i = 1; i < n; i++) {
		struct job *j = queue[i];
		int k = i - 1;
		while (k >= 0 && queue[k]->eff_prio > j->eff_prio) {
			queue[k + 1] = queue[k];
			k--;
		}
		queue[k + 1] = j;
	}
}

static bool worker_fits(const struct worker *w, const struct job *j) {
	return w->used && w->state == WORKER_ALIVE && w->conn != NULL && w->free_cores >= j->cores && w->free_ram_mb >= j->ram_mb && w->free_gpus >= j->gpus;
}

// the spec's tiebreaks: idle over busy, then fewer running jobs; then the lower ID
// todo (4D): lower CPU load goes before fewer running jobs; (13) a cached binary goes after idle
static bool better_worker(const struct worker *a, const struct worker *b) {
	bool a_idle = a->running_jobs == 0;
	bool b_idle = b->running_jobs == 0;

	if (a_idle != b_idle)
		return a_idle;
	if (a->running_jobs != b->running_jobs)
		return a->running_jobs < b->running_jobs;
	return a->id < b->id;
}

// the best qualifying worker, or NULL; runner_up is the next best, for the log
static struct worker *choose_worker(const struct job *j, struct worker **runner_up) {
	struct worker *best = NULL;
	struct worker *second = NULL;

	for (int i = 0; i < MAX_WORKERS; i++) {
		struct worker *w = &workers[i];
		if (!worker_fits(w, j))
			continue;
		if (best == NULL || better_worker(w, best)) {
			second = best;
			best = w;
		} else if (second == NULL || better_worker(w, second)) {
			second = w;
		}
	}
	*runner_up = second;
	return best;
}

static void log_choice(const struct job *j, const struct worker *w, const struct worker *runner_up) {
	if (runner_up == NULL)
		log_line("Job %d -> Worker %d (the only worker with room)", j->id, w->id);
	else if (w->running_jobs != runner_up->running_jobs)
		log_line("Job %d -> Worker %d (chosen over %d: %d vs %d running jobs)", j->id, w->id, runner_up->id, w->running_jobs, runner_up->running_jobs);
	else
		log_line("Job %d -> Worker %d (chosen over %d: both run %d jobs, lower ID)", j->id, w->id, runner_up->id, w->running_jobs);
}

static bool send_assign(struct worker *w, const struct job *j, const char *hash, uint64_t size) {
	// a file is sent under its own name; a PATH command is run by name
	const char *name = strrchr(j->path, '/');
	if (name == NULL)
		name = j->path;
	else
		name++;

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)j->id);
	buf_put_str(&b, name);
	buf_put_str(&b, hash);
	buf_put_u64(&b, size);
	buf_put_u32(&b, 0); // todo (13): 1 if the worker already has the file
	buf_put_u32(&b, (uint32_t)j->ram_mb);
	buf_put_u32(&b, (uint32_t)j->time_s);

	bool ok = !b.failed && conn_send(w->conn, MSG_JOB_ASSIGN, b.data, b.len);
	buf_free(&b);
	return ok;
}

static void fail_job(struct job *j, const char *reason) {
	j->state = JOB_FAILED;
	snprintf(j->diagnosis, sizeof(j->diagnosis), "%s", reason);
	log_line("Job %d QUEUED -> FAILED (%s)", j->id, reason);
	conn_event(j->user, "Job %d FAILED. Reason: %s.", j->id, reason);
}

static void start_job(struct job *j, struct worker *w, const struct worker *runner_up) {
	char hash[HASH_HEX_LEN + 1] = "";
	uint64_t size = 0;
	if (strchr(j->path, '/') != NULL) {
		char err[128];
		if (!transfer_open(j, hash, &size, err, sizeof(err))) {
			fail_job(j, err);
			return;
		}
	}

	log_choice(j, w, runner_up);
	if (!send_assign(w, j, hash, size)) {
		transfer_stop(j);
		log_line("Error: could not send job %d to worker %d; it stays QUEUED", j->id, w->id);
		return;
	}
	if (hash[0] != '\0')
		log_line("Job %d: sending %s (%llu bytes, sha256 %.8s...) -> Worker %d", j->id, j->path, (unsigned long long)size, hash, w->id);

	worker_take(w, j);
	j->state = JOB_RUNNING;
	j->worker_id = w->id;
	log_line("Job %d QUEUED -> RUNNING on Worker %d", j->id, w->id);
	conn_event(j->user, "Job %d RUNNING on Worker %d.", j->id, w->id);
}

static void schedule_pass(enum sched_algorithm algo) {
	int total = jobs_total();
	if (total == 0)
		return;

	if (algo == ALGO_PRIORITY)
		age_jobs(now_ms());

	struct job **queue = malloc((size_t)total * sizeof(*queue));
	if (queue == NULL) {
		log_line("Error: out of memory in the scheduling pass");
		return;
	}
	int n = 0;
	for (int id = 1; id <= total; id++) {
		struct job *j = job_find(id);
		if (j != NULL && j->state == JOB_QUEUED) {
			queue[n] = j;
			n++;
		}
	}
	// the job table is in submission order, which is already FIFO order
	if (algo == ALGO_PRIORITY)
		sort_by_priority(queue, n);

	for (int k = 0; k < n; k++) {
		struct worker *runner_up;
		struct worker *w = choose_worker(queue[k], &runner_up);
		if (w != NULL) {
			start_job(queue[k], w, runner_up);
			continue;
		}
		// FIFO: the oldest job blocks everything behind it; PRIORITY tries the next one
		if (algo == ALGO_FIFO)
			break;
	}
	free(queue);
}

void schedule_run_if_due(enum sched_algorithm algo) {
	if (!pass_wanted && now_ms() - last_pass_ms < TICK_MS)
		return;
	pass_wanted = false;
	last_pass_ms = now_ms();
	schedule_pass(algo);
}
