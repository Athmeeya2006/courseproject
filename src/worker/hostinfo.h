#ifndef HOSTINFO_H
#define HOSTINFO_H

long hostinfo_online_cores(void);
long hostinfo_total_ram_mb(void);
void hostinfo_cpu_start(void);
int hostinfo_cpu_load(int offered_cores);

#endif
