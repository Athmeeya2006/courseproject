# Worker terminals

Run from the project root, always with `sudo`.

The scheduler's IP is the fallback, used only if discovery gets no reply. Set it once in each terminal:

```sh
SCHED_IP=192.168.x.y
```

Self notes:

- Ctrl+C or `drain` drains the worker; it does not kill it. To kill it, from another terminal on that laptop run `sudo pkill -x worker`. That stops every worker on that laptop.

## Setup, FIFO, Priority: one worker

```sh
sudo ./worker $SCHED_IP 8080 -cores 1 -ram 1024
```

## Heartbeat

Once the client has submitted `nap`, kill the worker from another terminal:

```sh
sudo pkill -x worker
```

The scheduler shows SUSPECTED, then DEAD, then `RUNNING -> LOST -> QUEUED`. Start the worker again and the job runs as attempt 2:

```sh
sudo ./worker $SCHED_IP 8080 -cores 1 -ram 1024
```

## Load-aware: two workers

```sh
sudo ./worker $SCHED_IP 8080 -cores 4 -ram 2048
```

## Limits and Dependencies

The workers from 4D are enough. `forkbomb` only hits the process limit because the worker runs with `sudo`.

## Drain: add a worker

```sh
sudo ./worker $SCHED_IP 8080 -cores 2 -ram 1024
```

On the worker that runs the `nap` job (`status <id>` on the client shows which), type:

```text
drain
```

Ctrl+C does the same. The worker leaves once `nap` ends, after 100 s, or right away if the client cancels the job.

## Preemption and Fair-share: only one worker

Stop the others (`sudo pkill -x worker` on their laptops), then:

```sh
sudo ./worker $SCHED_IP 8080 -cores 4 -ram 2048
```

## Caching: W1 with 2 cores and W2 with 8, each with its own cache

```sh
sudo rm -rf cache cache_w1 cache_w2
sudo env OSN_CACHE_DIR=cache_w1 ./worker $SCHED_IP 8080 -cores 2 -ram 1024     # W1
sudo env OSN_CACHE_DIR=cache_w2 ./worker $SCHED_IP 8080 -cores 8 -ram 4096     # W2
```

Extra: delete a cached file, then have the client submit `nap` again. The scheduler logs `is no longer cached on Worker N, sending it`.

```sh
sudo rm cache_w2/*-nap
```

Extra check, LRU: run this as the only worker, then follow the LRU part of client.md.

```sh
sudo env OSN_CACHE_DIR=cache_lru OSN_CACHE_SIZE_MB=2 ./worker $SCHED_IP 8080 -cores 4 -ram 2048
```

## Migration: two workers

Any two of the workers above work, e.g. two of:

```sh
sudo ./worker $SCHED_IP 8080 -cores 2 -ram 1024
```

Extra check: instead of `migrate`, kill the worker running `counter` (`sudo pkill -x worker`). About 7 s later the job resumes on the other worker from its checkpoint.
