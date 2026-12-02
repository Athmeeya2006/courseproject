#include "scheduler.h"

static void handle_hello(struct conn *c, struct reader *r) {
	char user[USERNAME_MAX_LEN + 1];

	if (!reader_str(r, user, sizeof(user)) || !username_valid(user)) {
		log_line("Closing connection from %s: invalid login", c->ip);
		conn_close(c);
		return;
	}

	c->kind = CONN_CLIENT;
	strcpy(c->user, user);
	log_line("Client '%s' logged in from %s", c->user, c->ip);
	conn_send(c, MSG_HELLO_OK, NULL, 0);
}

static void handle_register(struct conn *c, struct reader *r) {
	uint32_t cores = reader_u32(r);
	uint32_t ram_mb = reader_u32(r);
	uint32_t gpus = reader_u32(r);

	if (r->failed || cores == 0 || ram_mb == 0 || cores > INT_MAX || ram_mb > INT_MAX || gpus > INT_MAX) {
		log_line("Closing connection from %s: invalid registration", c->ip);
		conn_close(c);
		return;
	}

	struct worker *w = worker_add(c, (int)cores, (int)ram_mb, (int)gpus);
	if (w == NULL) {
		log_line("Refusing worker from %s: the worker table is full", c->ip);
		conn_close(c);
		return;
	}

	c->kind = CONN_WORKER;
	c->worker = w;
	log_line("Worker %d connected. Cores: %d, RAM: %dMB, GPU: %d", w->id, w->cores, w->ram_mb, w->gpus);
	schedule_soon();

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)w->id);
	if (!b.failed)
		conn_send(c, MSG_REGISTER_OK, b.data, b.len);
	buf_free(&b);
}

// the job, if it's RUNNING on this connection's worker
static struct job *worker_job(struct conn *c, uint32_t id) {
	if (id > INT_MAX)
		return NULL;
	struct job *j = job_find((int)id);
	if (j == NULL || j->state != JOB_RUNNING || j->worker_id != c->worker->id)
		return NULL;
	return j;
}

static void handle_heartbeat(struct conn *c, struct reader *r) {
	struct worker *w = c->worker;

	uint32_t cpu_load = reader_u32(r);
	// each started job's figures, which status shows (5D)
	uint32_t count = reader_u32(r);
	for (uint32_t i = 0; i < count && !r->failed; i++) {
		uint32_t id = reader_u32(r);
		uint64_t rss_kb = reader_u64(r);
		uint64_t page_faults = reader_u64(r);
		uint64_t cpu_ms = reader_u64(r);
		struct job *j = worker_job(c, id);
		if (!r->failed && j != NULL) {
			j->usage_live = true;
			j->rss_kb = rss_kb;
			j->page_faults = page_faults;
			j->cpu_ms = cpu_ms;
		}
	}
	if (r->failed || cpu_load > 100) {
		log_line("Closing connection from worker %d: heartbeat doesn't parse", w->id);
		conn_close(c);
		return;
	}

	w->cpu_load = (int)cpu_load;
	w->last_heartbeat_ms = now_ms();
	if (w->state == WORKER_SUSPECTED) {
		w->state = WORKER_ALIVE;
		log_line("Worker %d -> ALIVE (heartbeat arrived)", w->id);
		char text[64];
		snprintf(text, sizeof(text), "Worker %d is ALIVE again.", w->id);
		jobs_tell_owners(w->id, text);
	}
	schedule_soon();
}

static void handle_job_output(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	const uint8_t *data;
	size_t len = reader_bytes(r, &data);
	if (r->failed) {
		log_line("Closing connection from worker %d: job output doesn't parse", c->worker->id);
		conn_close(c);
		return;
	}

	struct job *j = worker_job(c, id);
	if (j != NULL)
		job_add_output(j, data, len);
}

// a job that never started (e.g. its program arrived damaged) reports all zeros and has no figures
static void set_final_usage(struct job *j, uint64_t peak_kb, uint64_t page_faults, uint64_t cpu_ms) {
	if (peak_kb == 0 && page_faults == 0 && cpu_ms == 0)
		return;
	j->usage_final = true;
	j->peak_kb = peak_kb;
	j->page_faults = page_faults;
	j->cpu_ms = cpu_ms;
}

static void handle_job_done(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	uint32_t completed = reader_u32(r);
	char diagnosis[128];
	reader_str(r, diagnosis, sizeof(diagnosis));
	uint64_t peak_kb = reader_u64(r);
	uint64_t page_faults = reader_u64(r);
	uint64_t cpu_ms = reader_u64(r);
	if (r->failed) {
		log_line("Closing connection from worker %d: job report doesn't parse", c->worker->id);
		conn_close(c);
		return;
	}

	// a job cancelled while running: this confirms the kill, and only now are its cores and RAM free
	struct job *k = NULL;
	if (id <= INT_MAX)
		k = job_find((int)id);
	if (k != NULL && k->release_pending && k->worker_id == c->worker->id) {
		k->release_pending = false;
		set_final_usage(k, peak_kb, page_faults, cpu_ms);
		worker_release(c->worker, k);
		log_line("Job %d: Worker %d confirmed it stopped; its resources are free again", k->id, c->worker->id);
		schedule_soon();
		return;
	}

	struct job *j = worker_job(c, id);
	if (j == NULL) {
		log_line("Ignoring a report from worker %d about job %u, which isn't running there", c->worker->id, id);
		return;
	}

	transfer_stop(j);
	if (!completed && j->preempted_by != 0) {
		preempt_requeue(j, c->worker);
		return;
	}
	worker_release(c->worker, j);
	strcpy(j->diagnosis, diagnosis);
	set_final_usage(j, peak_kb, page_faults, cpu_ms);
	if (completed) {
		j->state = JOB_COMPLETED;
		log_line("Job %d RUNNING -> COMPLETED on Worker %d", j->id, c->worker->id);
		conn_event(j->user, "Job %d COMPLETED successfully.", j->id);
	} else {
		j->state = JOB_FAILED;
		log_line("Job %d RUNNING -> FAILED on Worker %d", j->id, c->worker->id);
		log_line("[ERROR] Job %d Failed. Diagnosis: %s.", j->id, diagnosis);
		conn_event(j->user, "Job %d FAILED. Reason: %s.", j->id, diagnosis);
	}
	logs_job_ended(j);
	deps_job_ended(j);
	schedule_soon();
}

static void handle_drain(struct conn *c) {
	worker_drain(c->worker);
	// it may leave once it has this and no jobs: TCP keeps order, so any job we gave it before is already there
	conn_send(c, MSG_DRAIN_OK, NULL, 0);
}

void handle_message(struct conn *c, uint32_t type, struct reader *r) {
	if (c->kind == CONN_NEW) {
		if (type == MSG_HELLO) {
			handle_hello(c, r);
		} else if (type == MSG_REGISTER) {
			handle_register(c, r);
		} else {
			log_line("Closing connection from %s: first message must be a login or a registration, got type %u", c->ip, type);
			conn_close(c);
		}
		return;
	}

	if (c->kind == CONN_CLIENT) {
		if (type == MSG_NODES)
			cmd_nodes(c);
		else if (type == MSG_SUBMIT)
			cmd_submit(c, r);
		else if (type == MSG_STATUS)
			cmd_status(c, r);
		else if (type == MSG_CANCEL)
			cmd_cancel(c, r);
		else if (type == MSG_CRONS)
			cmd_crons(c);
		else if (type == MSG_CANCEL_CRON)
			cmd_cancel_cron(c, r);
		else if (type == MSG_LOGS)
			cmd_logs(c, r);
		else if (type == MSG_LOGS_STOP)
			cmd_logs_stop(c, r);
		else
			log_line("Ignoring unexpected message type %u from client '%s'", type, c->user);
		return;
	}

	if (type == MSG_HEARTBEAT)
		handle_heartbeat(c, r);
	else if (type == MSG_JOB_OUTPUT)
		handle_job_output(c, r);
	else if (type == MSG_JOB_DONE)
		handle_job_done(c, r);
	else if (type == MSG_DRAIN)
		handle_drain(c);
	else
		log_line("Ignoring unexpected message type %u from worker %d", type, c->worker->id);
}
