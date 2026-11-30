#include "common.h"

long now_ms(void) {
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void sleep_ms(long ms) {
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000;
	// a signal can cut the sleep short; nanosleep leaves the time still to go in ts
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
		continue;
}
