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

static struct job *worker_job(struct conn *c, uint32_t id) {
	if (id > INT_MAX)
		return NULL;
	struct job *j = job_find((int)id);
	if (j == NULL || j->state != JOB_RUNNING || j->worker_id != c->worker->id)
		return NULL;
	return j;
}

static void handle_job_output(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	const uint8_t *data;
	size_t len = reader_bytes(r, &data);
	if (r->failed) {
		log_line("Ignoring output from worker %d that doesn't parse", c->worker->id);
		return;
	}

	struct job *j = worker_job(c, id);
	if (j != NULL)
		job_add_output(j, data, len);
}

static void handle_job_done(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	uint32_t completed = reader_u32(r);
	char diagnosis[128];
	reader_str(r, diagnosis, sizeof(diagnosis));
	if (r->failed) {
		log_line("Ignoring a job report from worker %d that doesn't parse", c->worker->id);
		return;
	}

	struct job *j = worker_job(c, id);
	if (j == NULL) {
		log_line("Ignoring a report from worker %d about job %u, which isn't running there", c->worker->id, id);
		return;
	}

	transfer_stop(j);
	worker_release(c->worker, j);
	strcpy(j->diagnosis, diagnosis);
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
	schedule_soon();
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
		else
			log_line("Ignoring unexpected message type %u from client '%s'", type, c->user);
		return;
	}

	if (type == MSG_JOB_OUTPUT)
		handle_job_output(c, r);
	else if (type == MSG_JOB_DONE)
		handle_job_done(c, r);
	else
		log_line("Ignoring unexpected message type %u from worker %d", type, c->worker->id);
}
