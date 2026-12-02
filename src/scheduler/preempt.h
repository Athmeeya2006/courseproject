#ifndef SCHEDULER_PREEMPT_H
#define SCHEDULER_PREEMPT_H

struct job;
struct worker;

bool preempt_held(struct job *j);
void preempt_new_pass(void);
void preempt_reached(const struct job *j);
bool preempt_kept_from(const struct worker *w, const struct job *j);
bool preempt_for(struct job *j);
void preempt_requeue(struct job *victim, struct worker *w);

#endif
