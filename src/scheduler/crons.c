#include "scheduler.h"

static struct cron *crons = NULL;
static int cron_count = 0;
static int cron_cap = 0;

struct cron *cron_add(void) {
	if (cron_count == cron_cap) {
		int cap = 16;
		if (cron_cap > 0)
			cap = cron_cap * 2;
		struct cron *grown = realloc(crons, (size_t)cap * sizeof(*crons));
		if (grown == NULL)
			return NULL;
		crons = grown;
		cron_cap = cap;
	}

	struct cron *t = &crons[cron_count];
	memset(t, 0, sizeof(*t));
	cron_count++;
	t->id = cron_count;
	t->active = true;
	t->next_ms = now_ms();
	return t;
}

static void inject(struct cron *t) {
	if (jobs_queued() >= JOB_QUEUE_MAX) {
		log_line("Cron %d skipped a run: the queue is full (%d jobs)", t->id, JOB_QUEUE_MAX);
		return;
	}
	struct job *j = job_add();
	if (j == NULL) {
		log_line("Error: out of memory adding a job for cron %d", t->id);
		return;
	}

	j->state = JOB_QUEUED;
	strcpy(j->user, t->user);
	strcpy(j->path, t->path);
	j->cores = t->cores;
	j->ram_mb = t->ram_mb;
	j->time_s = t->time_s;
	j->prio = t->prio;
	j->gpus = t->gpus;
	j->group = t->group;
	j->preemptible = t->preemptible;
	j->eff_prio = j->prio;
	j->queued_ms = now_ms();
	t->runs++;
	log_line("Cron %d injected Job %d (run #%d) for %s", t->id, j->id, t->runs, t->user);
	conn_event(t->user, "Cron %d injected Job %d (run #%d).", t->id, j->id, t->runs);
	schedule_soon();
}

void crons_tick(void) {
	long now = now_ms();

	for (int i = 0; i < cron_count; i++) {
		struct cron *t = &crons[i];
		if (!t->active || now < t->next_ms)
			continue;
		inject(t);
		t->next_ms += t->every_s * 1000L;
		if (t->next_ms <= now)
			t->next_ms = now + t->every_s * 1000L;
	}
}

void cmd_crons(struct conn *c) {
	struct buf text;
	buf_init(&text);

	char line[PATH_MAX + 128];
	snprintf(line, sizeof(line), "%-6s%-11s%-10s%-7s%-14s%s\n", "ID", "Status", "Every", "Runs", "User", "Command");
	buf_put_raw(&text, line, strlen(line));
	for (int i = 0; i < cron_count; i++) {
		struct cron *t = &crons[i];
		char every[24];
		snprintf(every, sizeof(every), "%ds", t->every_s);
		snprintf(line, sizeof(line), "%-6d%-11s%-10s%-7d%-14s%s\n", t->id, t->active ? "ACTIVE" : "CANCELLED", every, t->runs, t->user, t->path);
		buf_put_raw(&text, line, strlen(line));
	}
	if (cron_count == 0) {
		const char *none = "(no recurring jobs)\n";
		buf_put_raw(&text, none, strlen(none));
	}
	if (text.len > 0)
		text.len--;
	send_reply(c, REPLY_OK, &text);
	buf_free(&text);
}

void cmd_cancel_cron(struct conn *c, struct reader *r) {
	uint32_t id = reader_u32(r);
	if (r->failed) {
		log_line("Closing connection from client '%s': cancel-cron request doesn't parse", c->user);
		conn_close(c);
		return;
	}

	char text[96];
	if (id < 1 || id > (uint32_t)cron_count) {
		snprintf(text, sizeof(text), "no recurring job with ID %u", id);
		send_reply_str(c, REPLY_ERROR, text);
		return;
	}
	struct cron *t = &crons[id - 1];
	if (strcmp(t->user, c->user) != 0) {
		snprintf(text, sizeof(text), "cron %d belongs to %s", t->id, t->user);
		send_reply_str(c, REPLY_ERROR, text);
		return;
	}
	if (!t->active) {
		snprintf(text, sizeof(text), "cron %d is already cancelled", t->id);
		send_reply_str(c, REPLY_ERROR, text);
		return;
	}

	t->active = false;
	log_line("Cron %d cancelled by %s after %d runs", t->id, c->user, t->runs);
	snprintf(text, sizeof(text), "Cron %d cancelled. Jobs it already started keep going.", t->id);
	send_reply_str(c, REPLY_OK, text);
}
