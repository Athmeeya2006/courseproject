#include "scheduler.h"

bool preempt_held(struct job *j) {
	if (j->held_for == 0)
		return false;
	struct job *p = job_find(j->held_for);
	if (p != NULL && p->state == JOB_QUEUED)
		return true;
	log_line("Job %d: hold released (Job %d is %s)", j->id, j->held_for, p == NULL ? "gone" : job_state_name(p->state));
	j->held_for = 0;
	return false;
}

// the job the worker's room is kept for, while that job is still waiting to start
static struct job *keeper(const struct worker *w) {
	if (w->kept_for == 0)
		return NULL;
	struct job *p = job_find(w->kept_for);
	if (p == NULL || p->state != JOB_QUEUED)
		return NULL;
	return p;
}

// room kept for a job that has since started, ended or been cancelled is free again
void preempt_new_pass(void) {
	for (int i = 0; i < MAX_WORKERS; i++) {
		struct worker *w = &workers[i];
		w->kept_active = false;
		if (keeper(w) == NULL)
			w->kept_for = 0;
	}
}

// from here on in this pass, the room kept for j stays its own
void preempt_reached(const struct job *j) {
	for (int i = 0; i < MAX_WORKERS; i++) {
		if (workers[i].kept_for == j->id)
			workers[i].kept_active = true;
	}
}

// the worker's room is kept for a job that came before j in this pass. Jobs before that job in
// the order (older, or aged to priority 1) still come first, so FIFO never waits on itself
bool preempt_kept_from(const struct worker *w, const struct job *j) {
	return w->kept_active && w->kept_for != j->id && keeper(w) != NULL;
}

static bool in_flight(const struct job *j) {
	for (int id = 1; id <= jobs_total(); id++) {
		struct job *o = job_find(id);
		if (o->state == JOB_RUNNING && o->preempted_by == j->id)
			return true;
	}
	return false;
}

static bool victim_first(const struct job *a, const struct job *b) {
	if (a->prio != b->prio)
		return a->prio > b->prio;
	return a->id > b->id;
}

static bool fits(const struct worker *w, const struct job *j, struct job **victims, int n, int skip) {
	int cores = w->free_cores;
	int ram = w->free_ram_mb;
	int gpus = w->free_gpus;
	for (int i = 0; i < n; i++) {
		if (i == skip)
			continue;
		cores += victims[i]->cores;
		ram += victims[i]->ram_mb;
		gpus += victims[i]->gpus;
	}
	return cores >= j->cores && ram >= j->ram_mb && gpus >= j->gpus;
}

static int pick_victims(const struct worker *w, const struct job *j, struct job **victims, int max) {
	int n = 0;
	for (int id = 1; id <= jobs_total() && n < max; id++) {
		struct job *o = job_find(id);
		if (o->state != JOB_RUNNING || o->worker_id != w->id || !o->preemptible || o->preempted_by != 0 || o->migrating)
			continue;
		int k = n;
		while (k > 0 && victim_first(o, victims[k - 1])) {
			victims[k] = victims[k - 1];
			k--;
		}
		victims[k] = o;
		n++;
	}

	int used = 0;
	while (used < n && !fits(w, j, victims, used, -1))
		used++;
	if (!fits(w, j, victims, used, -1))
		return -1;

	for (int i = 0; i < used;) {
		if (fits(w, j, victims, used, i)) {
			for (int k = i; k < used - 1; k++)
				victims[k] = victims[k + 1];
			used--;
		} else {
			i++;
		}
	}
	return used;
}

bool preempt_for(struct job *j) {
	if (j->prio != PRIO_HIGHEST || in_flight(j))
		return false;

	struct job *best[WORKER_MAX_JOBS];
	int best_n = -1;
	struct worker *best_w = NULL;
	for (int i = 0; i < MAX_WORKERS; i++) {
		struct worker *w = &workers[i];
		if (!w->used || w->state != WORKER_ALIVE || w->conn == NULL)
			continue;
		// its room is already promised to another priority 1 job
		if (w->kept_for != j->id && keeper(w) != NULL)
			continue;
		struct job *victims[WORKER_MAX_JOBS];
		int n = pick_victims(w, j, victims, WORKER_MAX_JOBS);
		if (n <= 0 || (best_n != -1 && n >= best_n))
			continue;
		best_n = n;
		best_w = w;
		memcpy(best, victims, (size_t)n * sizeof(*victims));
	}
	if (best_w == NULL)
		return false;

	log_line("Job %d (prio %d) -> Worker %d: preempting %d job%s to make room; the room is kept for it until it starts", j->id, j->prio, best_w->id, best_n, best_n == 1 ? "" : "s");
	best_w->kept_for = j->id;
	best_w->kept_active = true;
	for (int i = 0; i < best_n; i++) {
		struct job *v = best[i];
		v->preempted_by = j->id;
		transfer_stop(v);
		worker_kill_job(best_w, v->id, KILL_PREEMPT);
		log_line("Job %d (prio %d) preempted on Worker %d for Job %d (kill sent)", v->id, v->prio, best_w->id, j->id);
	}
	return true;
}

void preempt_requeue(struct job *v, struct worker *w) {
	int by = v->preempted_by;

	worker_release(w, v);
	v->state = JOB_QUEUED;
	v->attempts--;
	v->queued_ms = now_ms() - v->waited_ms;
	v->held_for = by;
	v->preempted_by = 0;

	char marker[96];
	const char *newline = "";
	if (v->output.len > 0 && v->output.data[v->output.len - 1] != '\n')
		newline = "\n";
	int n = snprintf(marker, sizeof(marker), "%s--- preempted by Job %d on Worker %d ---\n", newline, by, w->id);
	job_add_output(v, (const uint8_t *)marker, (size_t)n);
	v->worker_id = 0;

	log_line("Job %d RUNNING -> QUEUED (preempted by Job %d, attempt not counted; held until Job %d starts)", v->id, by, by);
	conn_event(v->user, "Job %d was preempted by Job %d and moved back to QUEUED.", v->id, by);
	schedule_soon();
}
