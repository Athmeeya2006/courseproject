#include "scheduler.h"

// grows as jobs are submitted and keeps finished jobs for status; job N is jobs[N - 1]
static struct job *jobs = NULL;
static int job_count = 0;
static int job_cap = 0;

// returns NULL if out of memory; the pointer is only valid until the next job_add, which may move the table
struct job *job_add(void) {
	if (job_count == job_cap) {
		int cap = 64;
		if (job_cap > 0)
			cap = job_cap * 2;
		struct job *grown = realloc(jobs, (size_t)cap * sizeof(*jobs));
		if (grown == NULL)
			return NULL;
		jobs = grown;
		job_cap = cap;
	}

	struct job *j = &jobs[job_count];
	memset(j, 0, sizeof(*j));
	job_count++;
	j->id = job_count;
	return j;
}

struct job *job_find(int id) {
	if (id < 1 || id > job_count)
		return NULL;
	return &jobs[id - 1];
}

void job_add_output(struct job *j, const uint8_t *data, size_t len) {
	logs_forward(j, data, len);
	if (len >= OUTPUT_KEEP) {
		data += len - OUTPUT_KEEP;
		len = OUTPUT_KEEP;
	}
	if (j->output.len + len > OUTPUT_KEEP) {
		size_t drop = j->output.len + len - OUTPUT_KEEP;
		memmove(j->output.data, j->output.data + drop, j->output.len - drop);
		j->output.len -= drop;
	}
	buf_put_raw(&j->output, data, len);
	if (j->output.failed) {
		log_line("Error: out of memory keeping the output of job %d", j->id);
		j->output.len = 0;
		j->output.failed = false;
	}
}

// a QUEUED job that can't be started at all, e.g. its program can't be read
void job_fail(struct job *j, const char *reason) {
	j->state = JOB_FAILED;
	snprintf(j->diagnosis, sizeof(j->diagnosis), "%s", reason);
	log_line("Job %d QUEUED -> FAILED (%s)", j->id, reason);
	conn_event(j->user, "Job %d FAILED. Reason: %s.", j->id, reason);
	job_ended(j);
}

// the job reached a final state: nobody will resume it, so its checkpoint's bytes go
void job_ended(struct job *j) {
	buf_free(&j->checkpoint);
	logs_job_ended(j);
	deps_job_ended(j);
}

// sends text once to each user with a job RUNNING on the worker
void jobs_tell_owners(int worker_id, const char *text) {
	for (int i = 0; i < job_count; i++) {
		if (jobs[i].state != JOB_RUNNING || jobs[i].worker_id != worker_id)
			continue;

		bool told = false;
		for (int k = 0; k < i; k++) {
			if (jobs[k].state == JOB_RUNNING && jobs[k].worker_id == worker_id && strcmp(jobs[k].user, jobs[i].user) == 0) {
				told = true;
				break;
			}
		}
		if (!told)
			conn_event(jobs[i].user, "%s", text);
	}
}

int jobs_total(void) {
	return job_count;
}

int jobs_queued(void) {
	int n = 0;

	for (int i = 0; i < job_count; i++) {
		if (jobs[i].state == JOB_QUEUED)
			n++;
	}
	return n;
}

// a worker went DEAD: each job it was running is LOST, then QUEUED again, or FAILED_PERMANENT after its last attempt
void jobs_rescue(int worker_id) {
	for (int i = 0; i < job_count; i++) {
		struct job *j = &jobs[i];
		if (j->state != JOB_RUNNING || j->worker_id != worker_id)
			continue;

		transfer_stop(j);
		// a migration that never got its JOB_DONE: the worker died, so this counts as a lost attempt
		j->migrating = false;
		if (j->attempts >= MAX_ATTEMPTS) {
			j->state = JOB_FAILED_PERMANENT;
			snprintf(j->diagnosis, sizeof(j->diagnosis), "Its worker died on all %d attempts", MAX_ATTEMPTS);
			log_line("Job %d RUNNING -> LOST -> FAILED_PERMANENT (attempt %d of %d)", j->id, j->attempts, MAX_ATTEMPTS);
			conn_event(j->user, "Job %d FAILED_PERMANENT. Reason: %s.", j->id, j->diagnosis);
			job_ended(j);
			continue;
		}

		// it keeps its place (job ID order) and the aging it had reached; time spent running isn't waiting.
		// it goes back even when the queue is full: the spec never drops a job the scheduler requeues itself
		j->state = JOB_QUEUED;
		j->queued_ms = now_ms() - j->waited_ms;
		log_line("Job %d RUNNING -> LOST -> QUEUED (attempt %d of %d)", j->id, j->attempts, MAX_ATTEMPTS);
		conn_event(j->user, "Job %d (attempt %d) moved back to QUEUED.", j->id, j->attempts);

		// the output so far stays; the marker shows where the next attempt's output begins
		char marker[96];
		const char *newline = "";
		if (j->output.len > 0 && j->output.data[j->output.len - 1] != '\n')
			newline = "\n";
		int n = snprintf(marker, sizeof(marker), "%s--- attempt %d (Worker %d died) ---\n", newline, j->attempts + 1, j->worker_id);
		job_add_output(j, (const uint8_t *)marker, (size_t)n);
		j->worker_id = 0;
	}
}

const char *job_state_name(enum job_state state) {
	switch (state) {
	case JOB_WAITING:
		return "WAITING";
	case JOB_QUEUED:
		return "QUEUED";
	case JOB_RUNNING:
		return "RUNNING";
	case JOB_COMPLETED:
		return "COMPLETED";
	case JOB_FAILED:
		return "FAILED";
	case JOB_CANCELLED:
		return "CANCELLED";
	case JOB_LOST:
		return "LOST";
	case JOB_FAILED_PERMANENT:
		return "FAILED_PERMANENT";
	}
	return "UNKNOWN";
}
