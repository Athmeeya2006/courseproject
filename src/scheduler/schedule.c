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

// a PATH command has no hash, so no worker counts as having it
static bool has_program(const struct worker *w, const struct job *j) {
	return j->hash[0] != '\0' && worker_has_program(w, j->hash);
}

// the spec's tiebreaks: idle over busy, then the program cached (13), then lower CPU load, then fewer
// running jobs; then the lower ID
static bool better_worker(const struct worker *a, const struct worker *b, const struct job *j) {
	bool a_idle = a->running_jobs == 0;
	bool b_idle = b->running_jobs == 0;

	if (a_idle != b_idle)
		return a_idle;
	bool a_cached = has_program(a, j);
	bool b_cached = has_program(b, j);
	if (a_cached != b_cached)
		return a_cached;
	if (a->cpu_load != b->cpu_load)
		return a->cpu_load < b->cpu_load;
	if (a->running_jobs != b->running_jobs)
		return a->running_jobs < b->running_jobs;
	return a->id < b->id;
}

// the best qualifying worker other than avoid (0: none), or NULL; runner_up is the next best, for the log
static struct worker *pick_worker(const struct job *j, int avoid, struct worker **runner_up) {
	struct worker *best = NULL;
	struct worker *second = NULL;

	for (int i = 0; i < MAX_WORKERS; i++) {
		struct worker *w = &workers[i];
		if (!worker_fits(w, j) || w->id == avoid || preempt_kept_from(w, j))
			continue;
		if (best == NULL || better_worker(w, best, j)) {
			second = best;
			best = w;
		} else if (second == NULL || better_worker(w, second, j)) {
			second = w;
		}
	}
	*runner_up = second;
	return best;
}

// a migrated job goes back to the worker it left only if no other worker qualifies (14)
static struct worker *choose_worker(const struct job *j, struct worker **runner_up) {
	struct worker *w = pick_worker(j, j->migrated_from, runner_up);
	if (w == NULL && j->migrated_from != 0)
		w = pick_worker(j, 0, runner_up);
	return w;
}

static void log_choice(const struct job *j, const struct worker *w, const struct worker *runner_up) {
	// names the tiebreak that decided, in better_worker's order
	if (runner_up == NULL)
		log_line("Job %d -> Worker %d (the only worker with room)", j->id, w->id);
	else if ((w->running_jobs == 0) != (runner_up->running_jobs == 0))
		log_line("Job %d -> Worker %d (chosen over %d: idle vs busy)", j->id, w->id, runner_up->id);
	else if (has_program(w, j) != has_program(runner_up, j) && w->running_jobs == 0)
		log_line("Job %d -> Worker %d (chosen over %d: binary cached vs not cached, both idle)", j->id, w->id, runner_up->id);
	else if (has_program(w, j) != has_program(runner_up, j))
		log_line("Job %d -> Worker %d (chosen over %d: binary cached vs not cached, both busy)", j->id, w->id, runner_up->id);
	else if (w->cpu_load != runner_up->cpu_load)
		log_line("Job %d -> Worker %d (chosen over %d: CPU %d%% vs %d%%)", j->id, w->id, runner_up->id, w->cpu_load, runner_up->cpu_load);
	else if (w->running_jobs != runner_up->running_jobs)
		log_line("Job %d -> Worker %d (chosen over %d: both CPU %d%%, %d vs %d running jobs)", j->id, w->id, runner_up->id, w->cpu_load, w->running_jobs, runner_up->running_jobs);
	else
		log_line("Job %d -> Worker %d (chosen over %d: both CPU %d%% with %d running jobs, lower ID)", j->id, w->id, runner_up->id, w->cpu_load, w->running_jobs);
}

static bool send_assign(struct worker *w, const struct job *j, bool cached) {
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
	buf_put_str(&b, j->hash);
	buf_put_u64(&b, j->size);
	buf_put_u32(&b, cached);
	buf_put_u32(&b, (uint32_t)j->ram_mb);
	buf_put_u32(&b, (uint32_t)j->time_s);

	bool ok = !b.failed && conn_send(w->conn, MSG_JOB_ASSIGN, b.data, b.len);
	buf_free(&b);
	return ok;
}

// a job that saved its progress resumes from the latest checkpoint, which goes right before its JOB_ASSIGN (14)
static bool send_checkpoint(struct worker *w, const struct job *j) {
	if (j->checkpoint_seq == 0)
		return true;

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)j->id);
	buf_put_u32(&b, (uint32_t)j->checkpoint_seq);
	buf_put_bytes(&b, j->checkpoint.data, j->checkpoint.len);
	bool ok = !b.failed && conn_send(w->conn, MSG_CHECKPOINT_DATA, b.data, b.len);
	buf_free(&b);
	if (ok)
		log_line("Job %d: sending checkpoint #%d (%zu bytes) -> Worker %d", j->id, j->checkpoint_seq, j->checkpoint.len, w->id);
	return ok;
}

static void start_job(struct job *j, struct worker *w, const struct worker *runner_up) {
	// a worker that has the program in its cache gets only the hash
	bool cached = has_program(w, j);
	if (j->hash[0] != '\0' && !cached) {
		char err[128];
		if (!transfer_open(j, err, sizeof(err))) {
			job_fail(j, err);
			return;
		}
	}

	log_choice(j, w, runner_up);
	if (j->migrated_from != 0 && w->id == j->migrated_from)
		log_line("Job %d goes back to Worker %d, which it was migrated off: no other worker qualifies", j->id, w->id);
	else if (j->migrated_from != 0)
		log_line("Job %d: Worker %d left out, it was migrated off it", j->id, j->migrated_from);
	if (!send_checkpoint(w, j) || !send_assign(w, j, cached)) {
		transfer_stop(j);
		log_line("Error: could not send job %d to worker %d; it stays QUEUED", j->id, w->id);
		return;
	}
	if (cached)
		log_line("Job %d: %s already cached (sha256 %.8s...) on Worker %d, not sending", j->id, j->path, j->hash, w->id);
	else if (j->hash[0] != '\0')
		log_line("Job %d: sending %s (%llu bytes, sha256 %.8s...) -> Worker %d", j->id, j->path, (unsigned long long)j->size, j->hash, w->id);

	worker_take(w, j);
	j->wait_reason[0] = '\0';
	j->preempted_by = 0;
	j->held_for = 0;
	j->resend_failed = false;
	j->migrated_from = 0;
	j->state = JOB_RUNNING;
	j->worker_id = w->id;
	j->attempts++;
	j->waited_ms = now_ms() - j->queued_ms;
	// a new attempt starts measuring from scratch
	j->usage_live = false;
	j->usage_final = false;
	log_line("Job %d QUEUED -> RUNNING on Worker %d (attempt %d)", j->id, w->id, j->attempts);
	if (j->attempts == 1)
		conn_event(j->user, "Job %d RUNNING on Worker %d.", j->id, w->id);
	else
		conn_event(j->user, "Job %d (attempt %d) RUNNING on Worker %d.", j->id, j->attempts, w->id);
}

static bool worker_big_enough(const struct worker *w, const struct job *j) {
	return w->used && w->state != WORKER_DEAD && w->cores >= j->cores && w->ram_mb >= j->ram_mb && w->gpus >= j->gpus;
}

static void log_wait(struct job *j, enum sched_algorithm algo) {
	bool any = false;
	const struct worker *kept = NULL;
	for (int i = 0; i < MAX_WORKERS; i++) {
		if (worker_big_enough(&workers[i], j))
			any = true;
		if (kept == NULL && worker_fits(&workers[i], j) && preempt_kept_from(&workers[i], j))
			kept = &workers[i];
	}

	char reason[128];
	if (kept != NULL)
		snprintf(reason, sizeof(reason), "Worker %d has room, but it is kept for Job %d, which preempted jobs there", kept->id, kept->kept_for);
	else if (any)
		snprintf(reason, sizeof(reason), "no ALIVE worker has %d cores, %dMB RAM and %d GPUs free", j->cores, j->ram_mb, j->gpus);
	else
		snprintf(reason, sizeof(reason), "no worker has %d cores, %dMB RAM and %d GPUs in total", j->cores, j->ram_mb, j->gpus);
	if (strcmp(reason, j->wait_reason) == 0)
		return;

	strcpy(j->wait_reason, reason);
	if (algo == ALGO_FIFO)
		log_line("Job %d waits: %s (FIFO: the jobs behind it wait too)", j->id, reason);
	else
		log_line("Job %d waits: %s", j->id, reason);
}

static int cluster_cores(void) {
	int total = 0;
	for (int i = 0; i < MAX_WORKERS; i++) {
		if (workers[i].used && workers[i].state != WORKER_DEAD)
			total += workers[i].cores;
	}
	return total;
}

static bool over_quota(const char *user, int total) {
	int held = 0;
	for (int id = 1; id <= jobs_total(); id++) {
		struct job *o = job_find(id);
		if (o->state == JOB_RUNNING && strcmp(o->user, user) == 0)
			held += o->cores;
	}
	return total > 0 && held * 2 > total;
}

static struct job *quota_rival(const struct job *j, struct job **queue, int n, int total) {
	if (!over_quota(j->user, total))
		return NULL;
	for (int k = 0; k < n; k++) {
		struct job *o = queue[k];
		if (o->state == JOB_QUEUED && strcmp(o->user, j->user) != 0 && !over_quota(o->user, total))
			return o;
	}
	return NULL;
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

	int total_cores = cluster_cores();
	preempt_new_pass();
	for (int k = 0; k < n; k++) {
		if (preempt_held(queue[k]))
			continue;
		struct job *rival = quota_rival(queue[k], queue, n, total_cores);
		if (rival != NULL) {
			if (queue[k]->skipped_for != rival->id) {
				queue[k]->skipped_for = rival->id;
				log_line("Skipping Job %d (user %s, quota exceeded) in favor of Job %d (user %s)", queue[k]->id, queue[k]->user, rival->id, rival->user);
			}
			continue;
		}
		queue[k]->skipped_for = 0;

		// a program file is sent only once a hasher has hashed it; until then FIFO waits and PRIORITY moves on
		if (!hasher_ready(queue[k])) {
			if (algo == ALGO_FIFO)
				break;
			continue;
		}

		preempt_reached(queue[k]);
		struct worker *runner_up;
		struct worker *w = choose_worker(queue[k], &runner_up);
		if (w != NULL) {
			start_job(queue[k], w, runner_up);
			continue;
		}
		if (preempt_for(queue[k])) {
			if (algo == ALGO_FIFO)
				break;
			continue;
		}
		log_wait(queue[k], algo);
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
