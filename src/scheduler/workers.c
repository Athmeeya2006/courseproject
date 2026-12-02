#include "scheduler.h"

struct worker workers[MAX_WORKERS];
static int next_id = FIRST_WORKER_ID;

// an unused slot, else the slot of the oldest DEAD worker, else NULL
static struct worker *free_slot(void) {
	for (int i = 0; i < MAX_WORKERS; i++) {
		if (!workers[i].used)
			return &workers[i];
	}

	struct worker *oldest = NULL;
	for (int i = 0; i < MAX_WORKERS; i++) {
		if (workers[i].state == WORKER_DEAD && (oldest == NULL || workers[i].id < oldest->id))
			oldest = &workers[i];
	}
	return oldest;
}

struct worker *worker_add(struct conn *c, int cores, int ram_mb, int gpus) {
	struct worker *w = free_slot();
	if (w == NULL)
		return NULL;

	// a reused record still holds the cache list of the worker it belonged to
	free(w->cached);
	memset(w, 0, sizeof(*w));
	w->used = true;
	w->id = next_id;
	next_id++;
	w->state = WORKER_ALIVE;
	w->cores = cores;
	w->ram_mb = ram_mb;
	w->gpus = gpus;
	w->free_cores = cores;
	w->free_ram_mb = ram_mb;
	w->free_gpus = gpus;
	w->last_heartbeat_ms = now_ms();
	w->conn = c;
	return w;
}

// one counts as missed once HEARTBEAT_GRACE_MS have passed after it was due
static int missed_heartbeats(const struct worker *w, long now) {
	long late = now - w->last_heartbeat_ms - HEARTBEAT_GRACE_MS;
	if (late < 0)
		return 0;
	return (int)(late / HEARTBEAT_MS);
}

static void worker_dead(struct worker *w, int missed) {
	log_line("Worker %d -> DEAD (%d missed heartbeats)", w->id, missed);
	w->state = WORKER_DEAD;
	char text[64];
	snprintf(text, sizeof(text), "WARNING: Worker %d DEAD.", w->id);
	jobs_tell_owners(w->id, text);

	// if it was only frozen, it finds the connection closed when it wakes and kills its jobs, so none runs twice
	if (w->conn != NULL)
		conn_close(w->conn);

	jobs_rescue(w->id);
	w->free_cores = w->cores;
	w->free_ram_mb = w->ram_mb;
	w->free_gpus = w->gpus;
	w->running_jobs = 0;
	schedule_soon();
}

// a drained worker that finished its jobs leaves the cluster; any other turns SUSPECTED, then DEAD, as its heartbeats are missed
void worker_disconnected(struct worker *w) {
	w->conn = NULL;
	if (w->state == WORKER_DRAINING && w->running_jobs == 0) {
		log_line("Worker %d DRAINING -> left the cluster (drain complete)", w->id);
		w->used = false;
		return;
	}
	log_line("Worker %d disconnected", w->id);
}

// the worker's `drain` or Ctrl+C; its jobs carry on, but it gets no new ones
void worker_drain(struct worker *w) {
	if (w->state == WORKER_DRAINING)
		return;
	log_line("Worker %d %s -> DRAINING (drain started on the worker)", w->id, worker_state_name(w->state));
	w->state = WORKER_DRAINING;
	char text[96];
	snprintf(text, sizeof(text), "Worker %d DRAINING: it takes no new jobs and leaves once its jobs finish.", w->id);
	jobs_tell_owners(w->id, text);
}

// ALIVE -> SUSPECTED after one missed heartbeat, -> DEAD after DEAD_AFTER_MISSES; a heartbeat makes it ALIVE again
void workers_check_heartbeats(void) {
	long now = now_ms();

	for (int i = 0; i < MAX_WORKERS; i++) {
		struct worker *w = &workers[i];
		// a DRAINING worker stays DRAINING until it's DEAD
		if (!w->used || w->state == WORKER_DEAD)
			continue;

		int missed = missed_heartbeats(w, now);
		if (missed >= DEAD_AFTER_MISSES) {
			worker_dead(w, missed);
		} else if (missed > 0 && w->state == WORKER_ALIVE) {
			w->state = WORKER_SUSPECTED;
			log_line("Worker %d -> SUSPECTED (missed heartbeat)", w->id);
			char text[64];
			snprintf(text, sizeof(text), "WARNING: Worker %d SUSPECTED (missed heartbeat).", w->id);
			jobs_tell_owners(w->id, text);
		}
	}
}

void worker_take(struct worker *w, const struct job *j) {
	w->free_cores -= j->cores;
	w->free_ram_mb -= j->ram_mb;
	w->free_gpus -= j->gpus;
	w->running_jobs++;
}

void worker_release(struct worker *w, const struct job *j) {
	w->free_cores += j->cores;
	w->free_ram_mb += j->ram_mb;
	w->free_gpus += j->gpus;
	w->running_jobs--;
}

// false if the worker can't be reached; it then frees everything when it goes DEAD
bool worker_kill_job(struct worker *w, int job_id, enum kill_reason reason) {
	if (w->conn == NULL)
		return false;

	struct buf b;
	buf_init(&b);
	buf_put_u32(&b, (uint32_t)job_id);
	buf_put_u32(&b, (uint32_t)reason);
	bool ok = !b.failed && conn_send(w->conn, MSG_JOB_KILL, b.data, b.len);
	buf_free(&b);
	return ok;
}

// u32 count, then each hash as a str; it replaces what we knew. False if it doesn't parse
bool worker_read_cached(struct worker *w, struct reader *r) {
	uint32_t count = reader_u32(r);
	// each hash takes 4 + HASH_HEX_LEN bytes, so a count the payload can't hold is wrong
	if (r->failed || count > (r->len - r->pos) / (4 + HASH_HEX_LEN))
		return false;

	free(w->cached);
	w->cached = NULL;
	w->cached_count = 0;
	if (count == 0)
		return true;
	w->cached = malloc(count * sizeof(*w->cached));
	if (w->cached == NULL) {
		// knowing none of them only costs sending those programs again
		log_line("Error: out of memory keeping the cache list of worker %d", w->id);
		return true;
	}
	for (uint32_t i = 0; i < count; i++) {
		if (!reader_str(r, w->cached[i], sizeof(w->cached[i])) || strlen(w->cached[i]) != HASH_HEX_LEN)
			return false;
		w->cached_count++;
	}
	return true;
}

bool worker_has_program(const struct worker *w, const char *hash) {
	for (int i = 0; i < w->cached_count; i++) {
		if (strcmp(w->cached[i], hash) == 0)
			return true;
	}
	return false;
}

// its CACHE_MISS: the file is gone, so jobs that need it get the whole file
void worker_forget_program(struct worker *w, const char *hash) {
	for (int i = 0; i < w->cached_count; i++) {
		if (strcmp(w->cached[i], hash) == 0) {
			w->cached_count--;
			// the last one fills the gap; memmove, since it may be the same entry
			memmove(w->cached[i], w->cached[w->cached_count], sizeof(w->cached[i]));
			return;
		}
	}
}

struct worker *worker_find(int id) {
	for (int i = 0; i < MAX_WORKERS; i++) {
		if (workers[i].used && workers[i].id == id)
			return &workers[i];
	}
	return NULL;
}

const char *worker_state_name(enum worker_state state) {
	switch (state) {
	case WORKER_ALIVE:
		return "ALIVE";
	case WORKER_SUSPECTED:
		return "SUSPECTED";
	case WORKER_DEAD:
		return "DEAD";
	case WORKER_DRAINING:
		return "DRAINING";
	}
	return "UNKNOWN";
}
