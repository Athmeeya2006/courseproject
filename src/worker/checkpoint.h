#ifndef WORKER_CHECKPOINT_H
#define WORKER_CHECKPOINT_H

struct job;

bool checkpoint_receive(const uint8_t *payload, size_t len);
bool checkpoint_place(struct job *j);
bool checkpoint_make_dir(int job_id);
void checkpoint_send(int sched_fd, struct job *j, uid_t owner);

#endif
