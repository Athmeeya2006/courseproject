#include "worker.h"

long hostinfo_online_cores(void) {
	return sysconf(_SC_NPROCESSORS_ONLN);
}

long hostinfo_total_ram_mb(void) {
	long pages = sysconf(_SC_PHYS_PAGES);
	long page_size = sysconf(_SC_PAGESIZE);

	if (pages <= 0 || page_size <= 0)
		return -1;

	return pages * page_size / (1024 * 1024);
}

// CPU time counters at the start of the current measuring window
static uint64_t last_busy;
static uint64_t last_total;

// the machine's CPU time since boot, summed over all cores, in clock ticks
static bool read_cpu_times(uint64_t *busy, uint64_t *total) {
#ifdef __APPLE__
	// mach_host_self() adds a reference to the port each call, so ask for it once
	static mach_port_t host = MACH_PORT_NULL;
	if (host == MACH_PORT_NULL)
		host = mach_host_self();

	host_cpu_load_info_data_t info;
	mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
	if (host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&info, &count) != KERN_SUCCESS)
		return false;
	*busy = (uint64_t)info.cpu_ticks[CPU_STATE_USER] + info.cpu_ticks[CPU_STATE_SYSTEM] + info.cpu_ticks[CPU_STATE_NICE];
	*total = *busy + info.cpu_ticks[CPU_STATE_IDLE];
	return true;
#else
	FILE *f = fopen("/proc/stat", "r");
	if (f == NULL)
		return false;

	// the first line adds up every core: user nice system idle iowait irq softirq steal ...
	unsigned long long user = 0, nice = 0, system = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
	int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal);
	fclose(f);
	if (n < 4)
		return false;
	*busy = user + nice + system + irq + softirq + steal;
	*total = *busy + idle + iowait;
	return true;
#endif
}

// starts the first measuring window, so the first heartbeat measures the 2 s before it
void hostinfo_cpu_start(void) {
	if (!read_cpu_times(&last_busy, &last_total)) {
		last_busy = 0;
		last_total = 0;
	}
}

// how busy the machine was since the last call, as a share of the cores this worker offers (0-100)
int hostinfo_cpu_load(int offered_cores) {
	static bool warned = false;
	uint64_t busy;
	uint64_t total;

	if (!read_cpu_times(&busy, &total)) {
		if (!warned)
			log_line("Error: cannot read the CPU usage; reporting 0%% load.");
		warned = true;
		return 0;
	}

	uint64_t busy_ticks = busy - last_busy;
	uint64_t total_ticks = total - last_total;
	// a counter that went backwards wrapped around (macOS's are 32-bit): skip this window
	bool wrapped = busy < last_busy || total < last_total;
	last_busy = busy;
	last_total = total;
	long online = hostinfo_online_cores();
	if (wrapped || total_ticks == 0 || online < 1 || offered_cores < 1)
		return 0;

	// busy share of all cores, times the cores there are = busy cores; then a share of the cores we offer
	uint64_t load = busy_ticks * (uint64_t)online * 100 / (total_ticks * (uint64_t)offered_cores);
	if (load > 100)
		load = 100;
	return (int)load;
}
