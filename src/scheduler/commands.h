#ifndef SCHEDULER_COMMANDS_H
#define SCHEDULER_COMMANDS_H

// include sorting puts this header before conn.h and jobs.h
struct conn;
struct job;

void send_reply(struct conn *c, enum reply_status status, const struct buf *text);
void send_reply_str(struct conn *c, enum reply_status status, const char *s);
struct job *own_job(struct conn *c, uint32_t id);
void cmd_nodes(struct conn *c);
void cmd_submit(struct conn *c, struct reader *r);
void cmd_status(struct conn *c, struct reader *r);
void cmd_cancel(struct conn *c, struct reader *r);
void cmd_migrate(struct conn *c, struct reader *r);

#endif
