#include "worker.h"

// a job is everything in its process group; one that hasn't started yet has no processes
static bool started(const struct job *j) {
	return j->used && !j->receiving && j->pid > 0;
}

#ifdef __APPLE__

// macOS: each process in the group, from proc_pidinfo(); the children it has already reaped aren't counted
void usage_scan(struct job *jobs, int n) {
	static mach_timebase_info_data_t timebase;
	if (timebase.denom == 0)
		mach_timebase_info(&timebase);

	for (int i = 0; i < n; i++) {
		struct job *j = &jobs[i];
		if (!started(j))
			continue;
		j->rss_kb = 0;
		j->page_faults = 0;
		j->cpu_ms = 0;

		pid_t pids[256];
		int count = proc_listpgrppids(j->pid, pids, (int)sizeof(pids));
		for (int k = 0; k < count && k < 256; k++) {
			struct proc_taskinfo ti;
			if (proc_pidinfo(pids[k], PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) != (int)sizeof(ti))
				continue;
			// task times are in mach time units, which are only nanoseconds on Intel Macs
			uint64_t ns = (ti.pti_total_user + ti.pti_total_system) * timebase.numer / timebase.denom;
			j->rss_kb += ti.pti_resident_size / 1024;
			j->page_faults += (uint64_t)ti.pti_faults;
			j->cpu_ms += ns / 1000000;
		}
		if (j->rss_kb > j->peak_kb)
			j->peak_kb = j->rss_kb;
	}
}

#else

// Linux: one pass over /proc, adding each process to the job whose group it's in. A process's
// c* fields hold the children it has reaped, so their CPU time and faults still count after they exit
void usage_scan(struct job *jobs, int n) {
	long ticks = sysconf(_SC_CLK_TCK);
	long page_kb = sysconf(_SC_PAGESIZE) / 1024;
	if (ticks <= 0 || page_kb <= 0)
		return;

	for (int i = 0; i < n; i++) {
		jobs[i].rss_kb = 0;
		jobs[i].page_faults = 0;
		jobs[i].cpu_ms = 0;
	}

	DIR *d = opendir("/proc");
	if (d == NULL)
		return;
	for (;;) {
		struct dirent *e = readdir(d);
		if (e == NULL)
			break;
		// processes are the folders named by a number
		if (e->d_name[0] < '1' || e->d_name[0] > '9')
			continue;

		char path[PATH_MAX];
		snprintf(path, sizeof(path), "/proc/%s/stat", e->d_name);
		FILE *f = fopen(path, "r");
		if (f == NULL)
			continue;
		char line[1024];
		bool got = fgets(line, sizeof(line), f) != NULL;
		fclose(f);
		// the command name in (...) can hold spaces and brackets, so the fields start after the last ')'
		char *rest = got ? strrchr(line, ')') : NULL;
		if (rest == NULL)
			continue;

		// state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime cutime cstime
		int pgrp;
		unsigned long long minflt, cminflt, majflt, cmajflt, utime, stime, cutime, cstime;
		if (sscanf(rest + 1, " %*c %*d %d %*d %*d %*d %*u %llu %llu %llu %llu %llu %llu %llu %llu", &pgrp, &minflt, &cminflt, &majflt, &cmajflt, &utime, &stime, &cutime, &cstime) != 9)
			continue;

		struct job *j = NULL;
		for (int i = 0; i < n; i++) {
			if (started(&jobs[i]) && jobs[i].pid == pgrp)
				j = &jobs[i];
		}
		if (j == NULL)
			continue;
		j->page_faults += minflt + majflt + cminflt + cmajflt;
		j->cpu_ms += (utime + stime + cutime + cstime) * 1000 / (unsigned long long)ticks;

		// the resident size is the second field of statm, in pages
		snprintf(path, sizeof(path), "/proc/%s/statm", e->d_name);
		f = fopen(path, "r");
		if (f == NULL)
			continue;
		unsigned long long size, resident;
		if (fscanf(f, "%llu %llu", &size, &resident) == 2)
			j->rss_kb += resident * (unsigned long long)page_kb;
		fclose(f);
	}
	closedir(d);

	for (int i = 0; i < n; i++) {
		if (jobs[i].rss_kb > jobs[i].peak_kb)
			jobs[i].peak_kb = jobs[i].rss_kb;
	}
}

#endif
