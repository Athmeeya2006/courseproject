# OSN Course Project

## Building

```sh
make              # builds scheduler, worker and client in the project root
make scheduler    # or: make sch / make worker / make client
make clean        # removes build/ and the three binaries
make format       # clang-format on src/ and include/ (needs clang-format 18+)
```

## Special instructions

- **Run the worker under `sudo`** Without root, jobs run as your own user, with no `chown` and no `setuid`. The process limit (64) then counts all of your own processes, so a job that forks may fail at once.
- **Several workers on one machine:** give each its own `OSN_CACHE_DIR` using env vars. `OSN_CACHE_SIZE_MB` must be a whole number of at least 1, or the worker refuses to start.
- **Cached programs** are stored as `<sha256>-<name>` in the cache folder.
- **`<binary>`:**
  - A path containing `/` is a file that the scheduler sends to the worker.
  - A bare name always runs from the worker's `PATH`, even if a file with that name exists in the current directory. So submit `./hello`, not `hello`.
- **Stopping a worker:**
  - Ctrl+C on a worker drains it, the same as `drain`.
  - To kill it, use `kill <pid>`. The worker kills its jobs and exits, and the scheduler marks it SUSPECTED, then DEAD.
- **Limits and timings** are all `#define`s in [include/common.h](include/common.h).

## Assumptions and choices

### General

- **Concurrency:** every program is a single-threaded `poll()` event loop. The scheduler hashes program files in forked child processes, at most 4 at once, so its loop never blocks on a large file.
- **Slow peers:** a client or worker with more than 4 MB of unsent data is disconnected.
- **Users:** several logins with the same username are one user. They share jobs, events and the fair-share quota.
- **Permissions:**
  - Only a job's owner can `cancel`, `logs` or `migrate` it, or `cancel-cron` a template.
  - Anyone can see any job's `status`.
- **Client:**
  - It runs one command at a time. Lines typed while it waits for a reply run afterwards.
  - An invalid `-user` exits with a usage message instead of prompting.

### Connecting (2, 3)

- **At startup:** a worker or client that can't connect, after both discovery and the fallback, exits.
- **After a dropped connection:**
  - Both retry 8 times, waiting 0.5 s and then doubling the wait up to 64 s.
  - They run discovery again each time, then give up.
  - Ctrl+C on a worker that is reconnecting quits at once.
- **Worker IDs** start at 1001 and are never reused. The table holds 128 workers; when it is full, the oldest DEAD worker's slot is reused.

### Heartbeats and rescue (4C, 4D)

- **When a worker is declared SUSPECTED or DEAD:**
  - A heartbeat counts as missed 0.5 s after it was due, so a silent worker is SUSPECTED at 2.5 s and DEAD at 6.5 s.
  - A closed connection follows the same timeline instead of going DEAD at once.
  - When a worker goes DEAD, the scheduler closes its connection. A frozen worker that wakes up therefore registers again with a new ID.
- **CPU load** is not `getloadavg()`, which reacts too slowly.
  - It is the machine's busy CPU time over the last 2 s heartbeat window, as a share of the cores the worker offers.
  - It comes from `/proc/stat` on Linux and `host_statistics()` on macOS.
- **LOST** is only logged (`RUNNING -> LOST -> QUEUED`), never stored as a state.
- **Rescued jobs:**
  - A rescued job keeps its place in the queue and the aging it had reached.
  - Its output gets a `--- attempt N (Worker M died) ---` line.

### Queue and scheduling (4A, 4B)

- **The 1024 limit:**
  - It counts QUEUED jobs only.
  - When the queue is full, every submit is refused, WAITING ones too, and a cron run is skipped and logged.
  - Jobs the scheduler puts back itself still go in, and so do WAITING jobs whose dependencies have finished.
- **Hashing first:** a job is only tried once its program has been hashed. FIFO waits for the hash; PRIORITY moves on to the next job.
- **Aging** counts only time spent QUEUED, and it carries over across requeues.
- **Tiebreak:** after the spec's tiebreaks (idle, cached, CPU, jobs), the lower worker ID wins.

### Running jobs (5)

- **Job folder:** the worker, not the child, creates `/tmp/osn_job_<id>`, copies the program in and creates `output.log` before forking. The child then does `chdir`, `chown` and the rest of the five steps, in order.
- **Process groups:** each job runs in its own process group, and every kill is `kill(-pid, SIGKILL)`, so the job's children die with it.
- **`-ram`:**
  - The worker checks each job's resident memory every 500 ms, on Linux and macOS alike, and kills it with "Memory limit exceeded".
  - `RLIMIT_AS` is 2 × `-ram`, and only a backstop. At exactly `-ram`, allocations would fail before the job got near the limit, so a job that ignores failed `malloc`s (like `sample_test/leak`) would never be killed.
  - `RLIMIT_AS` isn't set at all on macOS, which refuses to lower it.
- **Wall clock:** the deadline starts at fork, so the time spent transferring the program doesn't count.
- **Exit codes:**
  - Exit 126 means the setup before `exec` failed; the reason is in the job's output.
  - Any `execvp` failure is exit 127, reported as "command not found".
- **Cleanup:** the job folder is deleted after the last output and checkpoint are sent, just before the final report.

### Cancel, logs, dependencies (5C, 6, 8)

- **Cancelling a RUNNING job** marks it CANCELLED as soon as the kill is sent. Its cores and RAM stay booked until the worker confirms the job has stopped.
- **`logs -f`:**
  - On a QUEUED job, it follows the job until it ends, even through requeues.
  - Each connection can follow one job at a time.
- **Dependencies:** depending on a job that has already failed or been cancelled gives a job that is CANCELLED at once, not a rejection.

### Draining (9)

- A DRAINING worker never turns SUSPECTED.
- Once it has drained, it disappears from `nodes`.
- If it disconnects while it still has jobs, it goes DEAD on the normal timeline and its jobs are rescued.

### Preemption (10)

- **Who can preempt:** only a job *submitted* with priority 1; reaching priority 1 by aging doesn't count. Preemption also works under FIFO, when that job is at the head of the queue.
- **Choosing victims:**
  - The scheduler picks the worker that needs the fewest victims.
  - It takes victims lowest priority first, then newest first.
  - It then drops any victim that isn't needed. So it can kill one higher-priority job instead of two lower-priority ones.
- **Kept room:** until the priority 1 job starts, the worker it preempted on is kept for it. Jobs after it in a pass can't use that worker; jobs before it (older, or aged to priority 1) still come first.

### Cron (12)

- If the timer falls behind, the missed runs are skipped instead of being started in a burst.

### Caching (13)

- **Hashing:** a program file is hashed again if its size or modification time has changed.
- **The scheduler's view** of a worker's cache is exactly what the worker last reported: at registration, and after each store and eviction.
- **Storing:** a program arrives as `.part_<job id>` and is renamed into the cache only once its SHA-256 matches. Leftover `.part_` files are deleted at startup.
- **LRU:**
  - "Used" means the file's modification time, which is set whenever a job starts from it, so the order survives a restart.
  - Eviction also runs at startup.
  - If only protected files are left, the cache stays over its limit.
- **A program the scheduler can't read at submit** is rejected, instead of being "run by path" as Section 13 says. The worker wouldn't have that file either.
- **A program that changed or became unreadable** by the time a resend is needed: the job is requeued without costing an attempt, and the program is hashed again.

### Checkpoints (14)

- **Numbering:** the scheduler numbers checkpoints itself, so the numbers continue across workers.
- **What gets sent:** only a regular file with a single link, owned by the job's user and at most 64 KB. This stops a job from making the root worker send some other file through a symlink.
- **After `migrate`:**
  - The job goes back to QUEUED only once the worker confirms it has stopped, so a checkpoint written on SIGTERM arrives first.
  - Any exit after a migrate counts as a migration, even exit 0.
  - If the worker dies during a migrate, that costs an attempt.

## Known bugs and limitations

- **A worker killed with `kill -9`** can't kill its jobs. They keep running as orphans while their rescued copies run on another worker. Every other way of stopping a worker kills its jobs first.
- **The worker receives each message with a blocking read,** so it waits for a whole 512 KB `BINARY_CHUNK` to arrive. A heartbeat that falls due during that wait goes out late. On a link slower than about 8 Mbps the worker can turn SUSPECTED during a transfer, and below about 1 Mbps it can turn DEAD.
- **A job that prints very fast stalls the worker.** Every 500 ms the worker reads and sends a job's new output until it has caught up, so a job like `yes` keeps it busy. Heartbeats go out late (the worker can turn SUSPECTED, or DEAD on a slow link) and its other checks wait. Nothing limits the size of `output.log` either: `yes` fills a 4 GB `/tmp` in a few seconds.
- **A cancelled or preempted job loses its last output.** The worker kills it without a final read of `output.log`, so whatever it wrote in the last 500 ms or so is never sent.

## AI Usage

- Sanyam: https://claude.ai/share/be76eb3e-c462-4dcc-9c04-f9d157793eaa
