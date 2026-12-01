#ifndef SCHEDULER_DEPS_H
#define SCHEDULER_DEPS_H

struct job;

bool deps_parse(const char *spec, int **deps, int *count, char *err, size_t err_size);
enum job_state deps_start_state(struct job *j);
void deps_pending_text(const struct job *j, char *out, size_t size);
void deps_job_ended(const struct job *done);

#endif
