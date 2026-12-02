#ifndef SCHEDULER_HASHER_H
#define SCHEDULER_HASHER_H

struct job;

void hasher_start(void);
int hasher_pollfds(struct pollfd *pfds);
void hasher_read(const struct pollfd *pfds, int n);
bool hasher_unchanged(const struct job *j);
bool hasher_ready(struct job *j);

#endif
