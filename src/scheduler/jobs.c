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
