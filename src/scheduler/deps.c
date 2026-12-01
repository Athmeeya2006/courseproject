#include "scheduler.h"

static bool ended_badly(enum job_state state) {
	return state == JOB_FAILED || state == JOB_FAILED_PERMANENT || state == JOB_CANCELLED;
}

static bool add_dep(int **deps, int *count, int *cap, int id) {
	for (int i = 0; i < *count; i++) {
		if ((*deps)[i] == id)
			return true;
	}
	if (*count == *cap) {
		int grown_cap = 8;
		if (*cap > 0)
			grown_cap = *cap * 2;
		int *grown = realloc(*deps, (size_t)grown_cap * sizeof(**deps));
		if (grown == NULL)
			return false;
		*deps = grown;
		*cap = grown_cap;
	}
	(*deps)[*count] = id;
	(*count)++;
	return true;
}

static bool add_group(int **deps, int *count, int *cap, int group, bool *found) {
	*found = false;
	for (int id = 1; id <= jobs_total(); id++) {
		struct job *o = job_find(id);
		if (o->group != group)
			continue;
		*found = true;
		if (!add_dep(deps, count, cap, id))
			return false;
	}
	return true;
}

bool deps_parse(const char *spec, int **deps, int *count, char *err, size_t err_size) {
	char copy[1024];
	snprintf(copy, sizeof(copy), "%s", spec);

	int *list = NULL;
	int n = 0;
	int cap = 0;
	char *save = NULL;
	for (char *t = strtok_r(copy, ",", &save); t != NULL; t = strtok_r(NULL, ",", &save)) {
		bool group = t[0] == 'g';
		int id;
		if (!parse_int(group ? t + 1 : t, 1, INT_MAX, &id)) {
			snprintf(err, err_size, "invalid dependency '%s'", t);
			free(list);
			return false;
		}

		bool ok = true;
		if (group) {
			bool found;
			ok = add_group(&list, &n, &cap, id, &found);
			if (ok && !found) {
				snprintf(err, err_size, "no group %d", id);
				free(list);
				return false;
			}
		} else {
			if (job_find(id) == NULL) {
				snprintf(err, err_size, "no job with ID %d", id);
				free(list);
				return false;
			}
			ok = add_dep(&list, &n, &cap, id);
		}
		if (!ok) {
			snprintf(err, err_size, "the scheduler is out of memory");
			free(list);
			return false;
		}
	}

	if (n == 0) {
		snprintf(err, err_size, "-depends-on needs at least one job");
		return false;
	}
	*deps = list;
	*count = n;
	return true;
}

enum job_state deps_start_state(struct job *j) {
	bool waiting = false;

	for (int i = 0; i < j->dep_count; i++) {
		struct job *d = job_find(j->deps[i]);
		if (ended_badly(d->state)) {
			snprintf(j->diagnosis, sizeof(j->diagnosis), "Dependency Job %d %s", d->id, job_state_name(d->state));
			return JOB_CANCELLED;
		}
		if (d->state != JOB_COMPLETED)
			waiting = true;
	}
	if (waiting)
		return JOB_WAITING;
	return JOB_QUEUED;
}

void deps_pending_text(const struct job *j, char *out, size_t size) {
	int pending = 0;

	out[0] = '\0';
	for (int i = 0; i < j->dep_count; i++) {
		if (job_find(j->deps[i])->state != JOB_COMPLETED)
			pending++;
	}

	int shown = 0;
	for (int i = 0; i < j->dep_count; i++) {
		if (job_find(j->deps[i])->state == JOB_COMPLETED)
			continue;
		const char *before = ", ";
		if (shown == 0)
			before = pending == 1 ? "Job " : "Jobs ";
		char item[32];
		snprintf(item, sizeof(item), "%s%d", before, j->deps[i]);
		if (strlen(out) + strlen(item) + 4 > size) {
			strcat(out, "...");
			return;
		}
		strcat(out, item);
		shown++;
	}
}

static bool depends_on(const struct job *j, int id) {
	for (int i = 0; i < j->dep_count; i++) {
		if (j->deps[i] == id)
			return true;
	}
	return false;
}

static bool all_completed(const struct job *j) {
	for (int i = 0; i < j->dep_count; i++) {
		if (job_find(j->deps[i])->state != JOB_COMPLETED)
			return false;
	}
	return true;
}

void deps_job_ended(const struct job *done) {
	for (int id = 1; id <= jobs_total(); id++) {
		struct job *w = job_find(id);
		if (w->state != JOB_WAITING || !depends_on(w, done->id))
			continue;

		if (ended_badly(done->state)) {
			w->state = JOB_CANCELLED;
			snprintf(w->diagnosis, sizeof(w->diagnosis), "Dependency Job %d %s", done->id, job_state_name(done->state));
			log_line("Job %d WAITING -> CANCELLED (dependency Job %d %s)", w->id, done->id, job_state_name(done->state));
			conn_event(w->user, "Job %d WAITING -> CANCELLED (dependency Job %d %s).", w->id, done->id, job_state_name(done->state));
			logs_job_ended(w);
			deps_job_ended(w);
		} else if (all_completed(w)) {
			w->state = JOB_QUEUED;
			w->queued_ms = now_ms();
			w->eff_prio = w->prio;
			log_line("Job %d WAITING -> QUEUED (dependencies done)", w->id);
			conn_event(w->user, "Job %d moved from WAITING to QUEUED (dependency satisfied).", w->id);
			schedule_soon();
		}
	}
}
