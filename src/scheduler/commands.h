#ifndef SCHEDULER_COMMANDS_H
#define SCHEDULER_COMMANDS_H

// include sorting puts this header before conn.h
struct conn;

void cmd_nodes(struct conn *c);
void cmd_submit(struct conn *c, struct reader *r);
void cmd_status(struct conn *c, struct reader *r);

#endif
