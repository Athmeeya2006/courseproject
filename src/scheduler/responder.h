#ifndef SCHEDULER_RESPONDER_H
#define SCHEDULER_RESPONDER_H

int responder_open(int udp_port);
void responder_handle(int fd, int tcp_port);

#endif
