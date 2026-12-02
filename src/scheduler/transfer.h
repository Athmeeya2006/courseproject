#ifndef SCHEDULER_TRANSFER_H
#define SCHEDULER_TRANSFER_H

struct job;
struct worker;

bool transfer_open(struct job *j, char *err, size_t err_size);
void transfer_pump(void);
void transfer_stop(struct job *j);
void transfer_resend(struct job *j, struct worker *w);
void transfer_requeue(struct job *j, struct worker *w);

#endif
