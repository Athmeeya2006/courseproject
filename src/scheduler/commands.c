#include "scheduler.h"

// appends one formatted piece to a reply's text
static void text_add(struct buf *text, const char *fmt, ...) {
	char line[256];
	va_list ap;

	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n < 0) {
		text->failed = true;
		return;
	}
	if ((size_t)n >= sizeof(line))
		n = (int)sizeof(line) - 1;
	buf_put_raw(text, line, (size_t)n);
}

void send_reply(struct conn *c, enum reply_status status, const struct buf *text) {
	struct buf b;

	buf_init(&b);
	buf_put_u32(&b, (uint32_t)status);
	buf_put_bytes(&b, text->data, text->len);
	if (text->failed || b.failed)
		log_line("Error: out of memory building a reply for client '%s'", c->user);
	else
		conn_send(c, MSG_REPLY, b.data, b.len);
	buf_free(&b);
}

void send_reply_str(struct conn *c, enum reply_status status, const char *s) {
	struct buf text;

	buf_init(&text);
	buf_put_raw(&text, s, strlen(s));
	send_reply(c, status, &text);
	buf_free(&text);
}

// the job with this ID if it belongs to the client's user; otherwise replies with the error and returns NULL
struct job *own_job(struct conn *c, uint32_t id) {
	struct job *j = NULL;
	if (id <= INT_MAX)
		j = job_find((int)id);

	char text[96];
	if (j == NULL) {
		snprintf(text, sizeof(text), "no job with ID %u", id);
		send_reply_str(c, REPLY_ERROR, text);
		return NULL;
	}
	if (strcmp(j->user, c->user) != 0) {
		snprintf(text, sizeof(text), "job %d belongs to %s", j->id, j->user);
		send_reply_str(c, REPLY_ERROR, text);
		return NULL;
	}
	return j;
}

// the client checked these already, but any program can connect and send a SUBMIT
static bool submit_valid(const char *path, uint32_t cores, uint32_t ram_mb, uint32_t time_s, uint32_t prio, uint32_t gpus, char *err, size_t err_size) {
	if (path[0] == '\0') {
		snprintf(err, err_size, "missing program path");
		return false;
	}
	if (cores < 1 || cores > INT_MAX) {
		snprintf(err, err_size, "-cores must be at least 1");
		return false;
	}
	if (ram_mb < 1 || ram_mb > INT_MAX) {
		snprintf(err, err_size, "-ram must be at least 1 MB");
		return false;
	}
	if (time_s < 1 || time_s > INT_MAX) {
		snprintf(err, err_size, "-time must be at least 1 second");
		return false;
	}
	if (prio < PRIO_HIGHEST || prio > PRIO_LOWEST) {
		snprintf(err, err_size, "-prio must be %d to %d", PRIO_HIGHEST, PRIO_LOWEST);
		return false;
	}
	if (gpus > INT_MAX) {
		snprintf(err, err_size, "-gpu is too large");
		return false;
	}

	// a name without '/' is a command the worker finds in its PATH, so there is no file to check
	if (strchr(path, '/') == NULL)
		return true;

	// the client sends full paths; a relative one would depend on the folder the scheduler started in
	if (path[0] != '/') {
		snprintf(err, err_size, "the program path must be absolute");
		return false;
	}
	struct stat st;
	if (stat(path, &st) < 0) {
		snprintf(err, err_size, "cannot open the program: %s", strerror(errno));
		return false;
	}
	if (!S_ISREG(st.st_mode)) {
		snprintf(err, err_size, "the program is not a regular file");
		return false;
	}
	// the scheduler reads the file to send it to the worker
	if (access(path, R_OK) < 0) {
		snprintf(err, err_size, "the scheduler cannot read the program: %s", strerror(errno));
		return false;
	}
	return true;
}

static void submit_cron(struct conn *c, const char *path, uint32_t cores, uint32_t ram_mb, uint32_t time_s, uint32_t prio, uint32_t gpus, uint32_t group, const char *depends, uint32_t every, bool preemptible) {
	if (depends[0] != '\0') {
		send_reply_str(c, REPLY_ERROR, "-every can't be combined with -depends-on");
		return;
	}
	if (every > INT_MAX / 1000) {
		send_reply_str(c, REPLY_ERROR, "-every is too large");
		return;
	}
	struct cron *t = cron_add();
	if (t == NULL) {
		send_reply_str(c, REPLY_ERROR, "the scheduler is out of memory");
		return;
	}
	strcpy(t->user, c->user);
	strcpy(t->path, path);
	t->cores = (int)cores;
	t->ram_mb = (int)ram_mb;
	t->time_s = (int)time_s;
	t->prio = (int)prio;
	t->gpus = (int)gpus;
	t->group = (int)group;
	t->every_s = (int)every;
	t->preemptible = preemptible;
	log_line("Cron %d registered by %s: %s every %ds", t->id, c->user, path, t->every_s);

	char reply[32];
	snprintf(reply, sizeof(reply), "cron %d", t->id);
	send_reply_str(c, REPLY_OK, reply);
	crons_tick();
}

void cmd_submit(struct conn *c, struct reader *r) {
	char path[PATH_MAX];

	reader_str(r, path, sizeof(path));
	uint32_t cores = reader_u32(r);
	uint32_t ram_mb = reader_u32(r);
	uint32_t time_s = reader_u32(r);
	uint32_t prio = reader_u32(r);
	uint32_t gpus = reader_u32(r);
	uint32_t group = reader_u32(r);
	char depends[1024];
	reader_str(r, depends, sizeof(depends));
	uint32_t every = reader_u32(r);
	uint32_t preemptible = reader_u32(r);
	if (r->failed) {
		log_line("Closing connection from client '%s': submit request doesn't parse", c->user);
		conn_close(c);
		return;
	}

	char err[128];
	if (!submit_valid(path, cores, ram_mb, time_s, prio, gpus, err, sizeof(err))) {
		log_line("Rejected job from %s: %s", c->user, err);
		send_reply_str(c, REPLY_ERROR, err);
		return;
	}

	if (group > INT_MAX) {
		send_reply_str(c, REPLY_ERROR, "-group is too large");
		return;
	}
	if (every > 0) {
		submit_cron(c, path, cores, ram_mb, time_s, prio, gpus, group, depends, every, preemptible != 0);
		return;
	}
	int *deps = NULL;
	int dep_count = 0;
	if (depends[0] != '\0' && !deps_parse(depends, &deps, &dep_count, err, sizeof(err))) {
		log_line("Rejected job from %s: %s", c->user, err);
		send_reply_str(c, REPLY_ERROR, err);
		return;
	}

	if (jobs_queued() >= JOB_QUEUE_MAX) {
		free(deps);
		log_line("Rejected job from %s: the queue is full (%d jobs)", c->user, JOB_QUEUE_MAX);
		send_reply_str(c, REPLY_QUEUE_FULL, "The job queue is full. Try again later.");
		return;
	}

	struct job *j = job_add();
	if (j == NULL) {
		log_line("Error: out of memory adding a job for %s", c->user);
		send_reply_str(c, REPLY_ERROR, "the scheduler is out of memory");
		free(deps);
		return;
	}
	j->group = (int)group;
	j->preemptible = preemptible != 0;
	j->deps = deps;
	j->dep_count = dep_count;
	j->state = deps_start_state(j);
	strcpy(j->user, c->user);
	strcpy(j->path, path);
	j->cores = (int)cores;
	j->ram_mb = (int)ram_mb;
	j->time_s = (int)time_s;
	j->prio = (int)prio;
	j->gpus = (int)gpus;
	j->eff_prio = j->prio;
	j->queued_ms = now_ms();
	char reply[160];
	if (j->state == JOB_WAITING) {
		char pending[128];
		deps_pending_text(j, pending, sizeof(pending));
		log_line("Job %d SUBMITTED by %s (WAITING on %s)", j->id, j->user, pending);
		snprintf(reply, sizeof(reply), "%d WAITING on %s", j->id, pending);
	} else if (j->state == JOB_CANCELLED) {
		log_line("Job %d SUBMITTED by %s -> CANCELLED (%s)", j->id, j->user, j->diagnosis);
		snprintf(reply, sizeof(reply), "%d CANCELLED: %s", j->id, j->diagnosis);
		job_ended(j);
	} else {
		log_line("Job %d SUBMITTED by %s", j->id, j->user);
		snprintf(reply, sizeof(reply), "%d", j->id);
	}
	schedule_soon();
	send_reply_str(c, REPLY_OK, reply);
}

// any user may ask about any job; status shows whose it is
void cmd_status(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	if (r->failed) {
		log_line("Closing connection from client '%s': status request doesn't parse", c->user);
		conn_close(c);
		return;
	}

	struct job *j = NULL;
	if (id <= INT_MAX)
		j = job_find((int)id);
	if (j == NULL) {
		char err[64];
		snprintf(err, sizeof(err), "no job with ID %u", id);
		send_reply_str(c, REPLY_ERROR, err);
		return;
	}

	// the spec's 5D layout
	struct buf text;
	buf_init(&text);
	text_add(&text, "Job %d [%s]\n", j->id, job_state_name(j->state));
	text_add(&text, " - User: %s\n", j->user);
	if (j->group > 0)
		text_add(&text, " - Group: %d\n", j->group);
	if (j->preemptible)
		text_add(&text, " - Preemptible: yes\n");
	if (j->state == JOB_WAITING) {
		char pending[128];
		deps_pending_text(j, pending, sizeof(pending));
		text_add(&text, " - Waiting on: %s\n", pending);
	}
	if (j->state == JOB_FAILED || j->state == JOB_FAILED_PERMANENT || j->state == JOB_CANCELLED)
		text_add(&text, " - Diagnosis: %s\n", j->diagnosis);

	// RAM in MB; CPU time in seconds with one decimal
	if (j->state == JOB_RUNNING && !j->usage_live) {
		text_add(&text, " - Current RAM: not measured yet (%dMB Limit)\n", j->ram_mb);
	} else if (j->state == JOB_RUNNING) {
		text_add(&text, " - Current RAM: %lluMB / %dMB Limit\n", (unsigned long long)(j->rss_kb / 1024), j->ram_mb);
		text_add(&text, " - Page Faults: %llu\n", (unsigned long long)j->page_faults);
		text_add(&text, " - CPU Time: %llu.%llus\n", (unsigned long long)(j->cpu_ms / 1000), (unsigned long long)(j->cpu_ms % 1000 / 100));
	} else if (j->usage_final) {
		text_add(&text, " - Peak RAM: %lluMB / %dMB Limit\n", (unsigned long long)(j->peak_kb / 1024), j->ram_mb);
		text_add(&text, " - Page Faults: %llu\n", (unsigned long long)j->page_faults);
		text_add(&text, " - CPU Time: %llu.%llus\n", (unsigned long long)(j->cpu_ms / 1000), (unsigned long long)(j->cpu_ms % 1000 / 100));
	}

	if (j->checkpoint_seq > 0)
		text_add(&text, " - Checkpoint: #%d, %zu bytes, saved %lds ago\n", j->checkpoint_seq, j->checkpoint_size, (now_ms() - j->checkpoint_ms) / 1000);

	if (j->worker_id == 0)
		text_add(&text, "[Job %d] Assigned to: None", j->id);
	else
		text_add(&text, "[Job %d] Assigned to: Worker %d", j->id, j->worker_id);
	send_reply(c, REPLY_OK, &text);
	buf_free(&text);
}

// only the job's owner may cancel it
void cmd_cancel(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	if (r->failed) {
		log_line("Closing connection from client '%s': cancel request doesn't parse", c->user);
		conn_close(c);
		return;
	}

	struct job *j = own_job(c, id);
	if (j == NULL)
		return;
	char text[96];
	if (j->state != JOB_QUEUED && j->state != JOB_RUNNING && j->state != JOB_WAITING) {
		snprintf(text, sizeof(text), "job %d has already finished (%s)", j->id, job_state_name(j->state));
		send_reply_str(c, REPLY_ERROR, text);
		return;
	}

	const char *was = job_state_name(j->state);
	if (j->state == JOB_RUNNING) {
		transfer_stop(j);
		struct worker *w = worker_find(j->worker_id);
		// the spec has it CANCELLED once the kill is sent; the worker's cores and RAM wait for its JOB_DONE
		j->release_pending = true;
		if (w != NULL && worker_kill_job(w, j->id, KILL_CANCEL))
			log_line("Job %d RUNNING -> CANCELLED (kill sent, requested by %s)", j->id, c->user);
		else
			log_line("Job %d RUNNING -> CANCELLED (worker %d unreachable, requested by %s)", j->id, j->worker_id, c->user);
	} else {
		log_line("Job %d %s -> CANCELLED (requested by %s)", j->id, was, c->user);
	}
	j->state = JOB_CANCELLED;
	snprintf(j->diagnosis, sizeof(j->diagnosis), "Cancelled (requested by %s)", c->user);
	conn_event(j->user, "Job %d %s -> CANCELLED (requested by %s).", j->id, was, c->user);
	job_ended(j);
	// a cancelled QUEUED job may have been holding up the queue
	schedule_soon();

	snprintf(text, sizeof(text), "Job %d cancelled.", j->id);
	send_reply_str(c, REPLY_OK, text);
}

// only the job's owner may move it; it resumes from its latest checkpoint, or restarts without one
void cmd_migrate(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	if (r->failed) {
		log_line("Closing connection from client '%s': migrate request doesn't parse", c->user);
		conn_close(c);
		return;
	}

	struct job *j = own_job(c, id);
	if (j == NULL)
		return;
	char text[128];
	if (j->state != JOB_RUNNING) {
		snprintf(text, sizeof(text), "job %d isn't RUNNING (it is %s), so it can't be migrated", j->id, job_state_name(j->state));
		send_reply_str(c, REPLY_ERROR, text);
		return;
	}
	// a kill is already on its way: an earlier migrate, a preemption, or a program that can't be sent again
	if (j->migrating || j->preempted_by != 0 || j->resend_failed) {
		snprintf(text, sizeof(text), "job %d is already being stopped on Worker %d", j->id, j->worker_id);
		send_reply_str(c, REPLY_ERROR, text);
		return;
	}
	struct worker *w = worker_find(j->worker_id);
	if (w == NULL || !worker_kill_job(w, j->id, KILL_MIGRATE)) {
		snprintf(text, sizeof(text), "cannot reach Worker %d to stop job %d", j->worker_id, j->id);
		send_reply_str(c, REPLY_ERROR, text);
		return;
	}

	transfer_stop(j);
	j->migrating = true;
	j->migrated_from = w->id;
	log_line("Job %d: migrating off Worker %d (requested by %s): SIGTERM, then SIGKILL after %d s", j->id, w->id, c->user, MIGRATE_GRACE_MS / 1000);
	if (j->checkpoint_seq > 0)
		snprintf(text, sizeof(text), "Migrating Job %d off Worker %d. It will resume from checkpoint #%d.", j->id, w->id, j->checkpoint_seq);
	else
		snprintf(text, sizeof(text), "Migrating Job %d off Worker %d. It will restart from the beginning (no checkpoint yet).", j->id, w->id);
	send_reply_str(c, REPLY_OK, text);
}

// DEAD workers are listed too, so you can see which ones died
void cmd_nodes(struct conn *c) {
	struct buf text;

	buf_init(&text);
	text_add(&text, "--- Cluster Status ---\n");
	text_add(&text, "%-6s%-11s%-20s%-18s%-18s%-6s%s\n", "ID", "Status", "Cores (Free/Total)", "RAM (Free/Total)", "GPU (Free/Total)", "CPU", "Jobs");

	// in ID order: a reused table slot is out of order otherwise
	int last_id = 0;
	for (;;) {
		struct worker *w = NULL;
		for (int i = 0; i < MAX_WORKERS; i++) {
			if (workers[i].used && workers[i].id > last_id && (w == NULL || workers[i].id < w->id))
				w = &workers[i];
		}
		if (w == NULL)
			break;
		last_id = w->id;

		char cores[32];
		char ram[32];
		char gpus[32];
		snprintf(cores, sizeof(cores), "%d / %d", w->free_cores, w->cores);
		snprintf(ram, sizeof(ram), "%d / %d", w->free_ram_mb, w->ram_mb);
		snprintf(gpus, sizeof(gpus), "%d / %d", w->free_gpus, w->gpus);
		// a DEAD worker's last load says nothing about now
		char cpu[16] = "-";
		if (w->state != WORKER_DEAD)
			snprintf(cpu, sizeof(cpu), "%d%%", w->cpu_load);
		text_add(&text, "%-6d%-11s%-20s%-18s%-18s%-6s%d\n", w->id, worker_state_name(w->state), cores, ram, gpus, cpu, w->running_jobs);
	}
	if (last_id == 0)
		text_add(&text, "(no workers)\n");

	text_add(&text, "----------------------");
	send_reply(c, REPLY_OK, &text);
	buf_free(&text);
}
