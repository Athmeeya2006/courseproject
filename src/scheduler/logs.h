#ifndef SCHEDULER_LOGS_H
#define SCHEDULER_LOGS_H

struct conn;
struct job;

void cmd_logs(struct conn *c, struct reader *r);
void cmd_logs_stop(struct conn *c, struct reader *r);
void logs_forward(const struct job *j, const uint8_t *data, size_t len);
void logs_job_ended(const struct job *j);

#endif
