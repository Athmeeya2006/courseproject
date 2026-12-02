#ifndef SCHEDULER_CRONS_H
#define SCHEDULER_CRONS_H

struct conn;

struct cron {
	int id;
	bool active;
	char user[USERNAME_MAX_LEN + 1];
	char path[PATH_MAX];
	int cores;
	int ram_mb;
	int time_s;
	int prio;
	int gpus;
	int group;
	int every_s;
	bool preemptible;
	int runs;
	long next_ms;
};

struct cron *cron_add(void);
void crons_tick(void);
void cmd_crons(struct conn *c);
void cmd_cancel_cron(struct conn *c, struct reader *r);

#endif
