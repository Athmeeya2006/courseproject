#ifndef SCHEDULER_SCHEDULE_H
#define SCHEDULER_SCHEDULE_H

void schedule_soon(void);
int schedule_timeout_ms(void);
void schedule_run_if_due(enum sched_algorithm algo);

#endif
