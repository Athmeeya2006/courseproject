#ifndef WORKER_CONN_H
#define WORKER_CONN_H

int conn_open(const struct config *cfg);
bool conn_register(int fd, const struct config *cfg);
int conn_reconnect(const struct config *cfg);

#endif
