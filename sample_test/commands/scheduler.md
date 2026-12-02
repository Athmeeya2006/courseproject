# Scheduler terminal

```sh
make && make -C sample_test
```

Laptop's IP for the others: `hostname -I` (Linux) or `ipconfig getifaddr en0` (macOS).

If another team's scheduler answers discovery, add `-discovery-port 9000` to the scheduler, every worker and every client.

## Setup

```sh
./scheduler 8080 FIFO
```

## Priority

Press Ctrl+C on the FIFO scheduler, then start:

```sh
./scheduler 8080 PRIORITY
```

- Restart within about a minute. Workers and clients reconnect by themselves; the worker gets a new ID.
- Job IDs start again at 1.
- Watch for `Job <B> aged: priority 3 -> 2`, then tell the client to submit job C.

## Heartbeat to Preemption

Keep the PRIORITY scheduler running. Lines to point at in its log:

## Fair-share

Press Ctrl+C, then start a FIFO scheduler:

```sh
./scheduler 8080 FIFO
```

Look for `Skipping Job 3 (user a1, quota exceeded) in favor of Job 4 (user a2)`.

