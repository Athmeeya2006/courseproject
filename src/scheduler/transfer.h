#ifndef SCHEDULER_TRANSFER_H
#define SCHEDULER_TRANSFER_H

struct job;

bool transfer_open(struct job *j, char hash[HASH_HEX_LEN + 1], uint64_t *size, char *err, size_t err_size);
void transfer_pump(void);
void transfer_stop(struct job *j);

#endif
