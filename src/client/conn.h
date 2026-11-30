#ifndef CONN_H
#define CONN_H

int conn_open(const struct config *cfg);
int conn_reconnect(const struct config *cfg);

#endif
