#ifndef WORKER_CACHE_H
#define WORKER_CACHE_H

long long mtime_ns(const struct stat *st);
void cache_evict(const char *keep);
bool cache_init(void);
void cache_touch(const char *path);
bool cache_find(const char *hash, char *path, size_t path_size);
void cache_temp_path(int job_id, char *path, size_t path_size);
bool cache_store(const char *temp, const char *hash, const char *name, char *path, size_t path_size);
bool cache_copy(const char *from, const char *to);
void cache_put_hashes(struct buf *b);
void cache_send_list(int sched_fd);

#endif
