# Client terminals

```sh
make && make -C sample_test
```

**Run clients on the scheduler's laptop** The client sends the program's absolute path and the scheduler opens that path itself. A client on another laptop only works if the project sits at the same absolute path there too, e.g. `/opt/cp` on every laptop.

```sh
SCHED_IP=127.0.0.1        # or the scheduler laptop's IP
```

## Setup

```sh
./client $SCHED_IP 8080 -user lordz
```

```text
nodes
submit ./sample_test/long -cores 1 -ram 50 -time 20 -prio 2
logs <id> -f
```

`logs -f` prints the output live and ends with `-- Job <id> finished --`. Ctrl+C returns to the prompt.

## FIFO: FIFO scheduler, one 1-core worker. Paste all five

```text
submit ./sample_test/medium -cores 1 -ram 50 -time 10 -prio 3
submit ./sample_test/quick  -cores 1 -ram 50 -time 10 -prio 3
submit ./sample_test/quick  -cores 1 -ram 50 -time 10 -prio 1
submit ./sample_test/quick  -cores 4 -ram 50 -time 10 -prio 2
submit ./sample_test/quick  -cores 1 -ram 50 -time 10 -prio 2
```

The first three run in submission order. The 4-core job waits (no worker has 4 cores), and the last one waits behind it.

```text
cancel <id of the 4-core job>
```

Then the last one runs.

## Priority: after the scheduler restarts as PRIORITY

The client reconnects by itself, and job IDs start again at 1. Paste the same five jobs as above.

Expected order: 1, 3, 5, 2. Job 4 stays queued.

```text
cancel 4
```

Aging, with jobs A and B right after each other:

```text
submit ./sample_test/hold  -cores 1 -ram 50 -time 20 -prio 1
submit ./sample_test/quick -cores 1 -ram 50 -time 10 -prio 3
```

When the scheduler logs `Job <B> aged: priority 3 -> 2`, submit job C. You have about 4 s, because A runs for 14 s.

```text
submit ./sample_test/quick -cores 1 -ram 50 -time 10 -prio 2
```

Expected completion order: A, B, C.

## Heartbeat

```text
submit ./sample_test/nap -cores 1 -ram 50 -time 100 -prio 2
```

Then the worker is killed. Expected events:

- `WARNING: Worker N SUSPECTED (missed heartbeat).`
- `WARNING: Worker N DEAD.`
- `Job <id> (attempt 1) moved back to QUEUED.`

## Load-aware: two 4-core workers

```text
submit ./sample_test/long -cores 1 -ram 50 -time 100 -prio 2
submit ./sample_test/long -cores 1 -ram 50 -time 100 -prio 2
nodes
```

The two jobs run on different workers.

## Limiting a job

```text
submit ./sample_test/spin -cores 1 -ram 50 -time 3 -prio 2
submit ./sample_test/segv -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/leak -cores 1 -ram 100 -time 30 -prio 2
status <leak id>
submit ./sample_test/forkbomb -cores 1 -ram 50 -time 10 -prio 2
logs <forkbomb id>
```

| Job | Result |
|---|---|
| `spin` | `Wall-clock timeout exceeded (3s limit)` |
| `segv` | `Terminated by signal 11 (SIGSEGV - Segmentation Fault)` |
| `leak` | Killed after about 10 s with `Memory limit exceeded (100MB limit)`. Repeat `status` to see its RAM climb. |
| `forkbomb` | `Exited with code 1`. `logs` shows `fork() failed after ~60 children`. |

Extra checks:

```text
submit ./sample_test/exit3 -cores 1 -ram 50 -time 10 -prio 2
submit nosuchcmd -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/nap -cores 1 -ram 50 -time 3 -prio 2
submit ./sample_test/nap -cores 1 -ram 50 -time 100 -prio 2
cancel <id of the last nap>
```

Expected:

| Job | Result |
|---|---|
| `exit3` | `Exited with code 3` |
| `nosuchcmd` | `Exited with code 127 (command not found)` |
| `nap -time 3` | `Wall-clock timeout exceeded (3s limit)`, even though it only sleeps |
| `nap -time 100`, cancelled | `Job <id> RUNNING -> CANCELLED (requested by lordz).` |

## Dependency

```text
submit ./sample_test/medium -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/medium -cores 1 -ram 50 -time 10 -prio 2 -depends-on <first medium id>
```

The second job is WAITING until the first completes, then `moved from WAITING to QUEUED (dependency satisfied)`.

### Failed dependency

`exit3` fails at once, so put it behind a `medium` job; that way the cancel happens while you watch:

```text
submit ./sample_test/medium -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/exit3  -cores 1 -ram 50 -time 10 -prio 2 -depends-on <medium id>
submit ./sample_test/hello  -cores 1 -ram 50 -time 10 -prio 2 -depends-on <exit3 id>
```

Expected: `exit3` fails, and then `Job <hello id> WAITING -> CANCELLED (dependency Job <exit3 id> FAILED).`

If you submit `exit3` alone first, a job that depends on it is CANCELLED straight away, because the dependency has already failed.

### Group dependency

```text
submit ./sample_test/medium -cores 1 -ram 50 -time 10 -prio 2 -group 3
submit ./sample_test/medium -cores 1 -ram 50 -time 10 -prio 2 -group 3
submit ./sample_test/quick  -cores 1 -ram 50 -time 10 -prio 2 -depends-on g3
```

Errors to show: `-depends-on 999` gives `no job with ID 999`, and `-depends-on g42` gives `no group 42`.

## Drain: after the new worker joins

```text
submit ./sample_test/nap -cores 1 -ram 50 -time 100 -prio 2
status <id>
```

`status` shows `Assigned to: Worker N`; type `drain` on that worker. Then:

```text
nodes
cancel <id>
```

`nodes` shows that worker as `DRAINING`. The `cancel` is optional; it lets the drained worker exit at once instead of after 100 s.

## Preemption: one 4-core worker

```text
submit ./sample_test/long  -cores 4 -ram 50 -time 100 -prio 3 -preemptible
submit ./sample_test/hello -cores 4 -ram 50 -time 10  -prio 1
```

Expected:

1. `Job <long> was preempted by Job <hello> and moved back to QUEUED.`
2. `hello` runs.
3. `long` runs again from the start.

## Fair-share: FIFO scheduler, one 4-core worker, two clients

```sh
./client $SCHED_IP 8080 -user a1
./client $SCHED_IP 8080 -user a2
```

```text
a1: submit ./sample_test/nap   -cores 3 -ram 50 -time 100 -prio 2
a2: submit ./sample_test/nap   -cores 1 -ram 50 -time 100 -prio 2
a1: submit ./sample_test/hello -cores 1 -ram 50 -time 10  -prio 2
a2: submit ./sample_test/hello -cores 1 -ram 50 -time 10  -prio 2
a2: cancel 2
```

Only the owner can cancel a job, so `cancel 2` must be typed in a2's client.

Expected: the scheduler logs `Skipping Job 3 (user a1, quota exceeded) in favor of Job 4 (user a2)`, and Job 4 runs first.

Clean up afterwards with `cancel 1` in a1's client.

## Cron

```text
submit ./sample_test/hello -cores 1 -ram 50 -time 10 -prio 2 -every 5
crons
cancel-cron <template id>
cancel-cron <template id>
```

Expected:

- Events like `Cron 1 injected Job N (run #k).`
- The second `cancel-cron` gives `cron 1 is already cancelled`.

## Caching: W1 (2 cores) and W2 (8 cores), fresh caches

Submit these one after another (a second apart is fine):

```text
submit ./sample_test/nap  -cores 3 -ram 50 -time 100 -prio 2
submit ./sample_test/nap  -cores 3 -ram 50 -time 100 -prio 2
submit ./sample_test/hold -cores 1 -ram 50 -time 30  -prio 2
submit ./sample_test/nap  -cores 1 -ram 50 -time 100 -prio 2
```

| Job | Goes to | Why |
|---|---|---|
| A, the first `nap` | W2 | the only worker with 3 free cores |
| B, the second `nap` | W2 | the only worker with 3 free cores; `nap` is already cached there |
| C, `hold` | W1 | idle vs busy |
| D, the last `nap` | W2 | both busy, binary cached vs not cached |

Clean up with `cancel` on A, B and D.

### Extra checks

- Submit the same program twice: the scheduler logs `sending`, then `already cached ... not sending`.
- Deleted cached file: after `sudo rm cache_w2/*-nap` on W2's laptop, submit `nap` again. It is sent again and the job still runs.

### LRU, with the `cache_lru` worker from worker.md as the only worker

First build three programs of about 0.7 MB each:

```sh
for n in a b c; do
cat > /tmp/big_$n.c <<EOF
#include <stdio.h>
static char pad[700000] = {1};
int main(void) { printf("big $n %d\n", pad[0]); return 0; }
EOF
cc -o sample_test/big_$n /tmp/big_$n.c
done
```

Submit A, B, A, C, waiting for each to complete:

```text
submit ./sample_test/big_a -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/big_b -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/big_a -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/big_c -cores 1 -ram 50 -time 10 -prio 2
submit ./sample_test/big_b -cores 1 -ram 50 -time 10 -prio 2
```

Expected:

- When C arrives, the worker evicts B, not A.
- The last `big_b` needs a full transfer again.

## Migration: two workers

```text
submit ./sample_test/counter -cores 1 -ram 50 -time 120 -prio 2
```

About 10 s later:

```text
status <id>
migrate <id>
logs <id>
```

- `status` shows the worker and `Checkpoint: #N`.
- `migrate` prints `Migrating Job <id> off Worker N. It will resume from checkpoint #N.`
- `logs` shows `--- migrated off Worker N ---` and then `RESUMED from saved step ...`.

Errors to show: `migrate 999` (no such job) and `migrate <id of a finished job>` (not RUNNING).
