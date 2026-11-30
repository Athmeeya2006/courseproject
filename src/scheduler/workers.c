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
	w->conn = c;
	return w;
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
