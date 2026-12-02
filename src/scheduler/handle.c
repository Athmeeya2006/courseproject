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
	// the programs it already has; the connection isn't a worker's yet, so closing it leaves the record unused
	if (!worker_read_cached(w, r)) {
		log_line("Closing connection from %s: invalid registration", c->ip);
		w->used = false;
		conn_close(c);
		return;
	}

	c->kind = CONN_WORKER;
	c->worker = w;
	log_line("Worker %d connected. Cores: %d, RAM: %dMB, GPU: %d", w->id, w->cores, w->ram_mb, w->gpus);
	if (w->cached_count > 0)
		log_line("Worker %d has %d programs cached", w->id, w->cached_count);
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

// the job stopped for a migrate (it may even have exited 0 after its SIGTERM): back to the queue without
// costing an attempt, keeping its place and aging like a rescued job
static void migrate_requeue(struct job *j, struct worker *w) {
	worker_release(w, j);
	j->state = JOB_QUEUED;
	j->attempts--;
	j->queued_ms = now_ms() - j->waited_ms;
	j->migrating = false;

	char marker[96];
	const char *newline = "";
	if (j->output.len > 0 && j->output.data[j->output.len - 1] != '\n')
		newline = "\n";
	int n = snprintf(marker, sizeof(marker), "%s--- migrated off Worker %d ---\n", newline, w->id);
	job_add_output(j, (const uint8_t *)marker, (size_t)n);
	j->worker_id = 0;

	log_line("Job %d RUNNING -> QUEUED (migrated off Worker %d, attempt not counted)", j->id, w->id);
	if (j->checkpoint_seq > 0)
		conn_event(j->user, "Job %d stopped on Worker %d and moved back to QUEUED; it resumes from checkpoint #%d.", j->id, w->id, j->checkpoint_seq);
	else
		conn_event(j->user, "Job %d stopped on Worker %d and moved back to QUEUED; it restarts from the beginning (no checkpoint).", j->id, w->id);
	schedule_soon();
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
	if (j->migrating) {
		migrate_requeue(j, c->worker);
		return;
	}
	if (!completed && j->preempted_by != 0) {
		preempt_requeue(j, c->worker);
		return;
	}
	if (!completed && j->resend_failed) {
		transfer_requeue(j, c->worker);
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
	job_ended(j);
	schedule_soon();
}

// a running job saved its progress; only the latest checkpoint is kept, to resume from (14)
static void handle_checkpoint(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	const uint8_t *data;
	size_t len = reader_bytes(r, &data);
	if (r->failed || len > CHECKPOINT_MAX) {
		log_line("Closing connection from worker %d: checkpoint doesn't parse", c->worker->id);
		conn_close(c);
		return;
	}

	struct job *j = worker_job(c, id);
	if (j == NULL)
		return;
	// copied first, so running out of memory keeps the previous one
	struct buf copy;
	buf_init(&copy);
	buf_put_raw(&copy, data, len);
	if (copy.failed) {
		log_line("Error: out of memory keeping a checkpoint of job %d", j->id);
		buf_free(&copy);
		return;
	}
	buf_free(&j->checkpoint);
	j->checkpoint = copy;
	j->checkpoint_seq++;
	j->checkpoint_size = len;
	j->checkpoint_ms = now_ms();
	log_line("Job %d: checkpoint #%d from Worker %d (%zu bytes)", j->id, j->checkpoint_seq, c->worker->id, len);
}

// sent after the worker stores a new program: everything in its cache now
static void handle_cache_list(struct conn *c, struct reader *r) {
	if (!worker_read_cached(c->worker, r)) {
		log_line("Closing connection from worker %d: cache list doesn't parse", c->worker->id);
		conn_close(c);
		return;
	}
	log_line("Worker %d now has %d programs cached", c->worker->id, c->worker->cached_count);
}

// the program we said it had cached is gone; it waits for the whole file, and this isn't a new attempt
static void handle_cache_miss(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	char hash[HASH_HEX_LEN + 1];
	reader_str(r, hash, sizeof(hash));
	if (r->failed) {
		log_line("Closing connection from worker %d: cache miss doesn't parse", c->worker->id);
		conn_close(c);
		return;
	}

	worker_forget_program(c->worker, hash);
	struct job *j = worker_job(c, id);
	// e.g. cancelled or preempted meanwhile: the kill we sent cleans it up on the worker
	if (j == NULL || j->preempted_by != 0 || strcmp(j->hash, hash) != 0)
		return;
	transfer_resend(j, c->worker);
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
		else if (type == MSG_MIGRATE)
			cmd_migrate(c, r);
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
	else if (type == MSG_CACHE_LIST)
		handle_cache_list(c, r);
	else if (type == MSG_CACHE_MISS)
		handle_cache_miss(c, r);
	else if (type == MSG_CHECKPOINT)
		handle_checkpoint(c, r);
	else
		log_line("Ignoring unexpected message type %u from worker %d", type, c->worker->id);
}
