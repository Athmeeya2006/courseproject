#include "worker.h"

// CACHE_DIR, or OSN_CACHE_DIR when set (several workers on one machine need a folder each)
static char cache_dir[PATH_MAX];
// in bytes: CACHE_SIZE_MB, or OSN_CACHE_SIZE_MB when set
static uint64_t cache_limit;

// a program is stored as <hash>-<name>, one file per hash; one still arriving is .part_<job id>
static bool entry_hash(const char *file, char hash[HASH_HEX_LEN + 1]) {
	if (strlen(file) <= HASH_HEX_LEN + 1 || file[HASH_HEX_LEN] != '-' || strspn(file, "0123456789abcdef") != HASH_HEX_LEN)
		return false;
	memcpy(hash, file, HASH_HEX_LEN);
	hash[HASH_HEX_LEN] = '\0';
	return true;
}

// a file's modification time in nanoseconds; for a cached program, when a job last started from it (cache_touch)
long long mtime_ns(const struct stat *st) {
#ifdef __APPLE__
	return (long long)st->st_mtimespec.tv_sec * 1000000000LL + st->st_mtimespec.tv_nsec;
#else
	return (long long)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
#endif
}

// one pass over the folder: returns the programs' total size and sets count (.part_ files don't count). victim
// gets the least recently used program that may be evicted, or "": never keep (the hash just stored) and never
// one a running job started from
static uint64_t scan(DIR *d, const char *keep, int *count, char victim[NAME_MAX + 1]) {
	uint64_t total = 0;
	long long victim_time = 0;

	*count = 0;
	victim[0] = '\0';
	rewinddir(d);
	for (;;) {
		struct dirent *e = readdir(d);
		if (e == NULL)
			break;
		char hash[HASH_HEX_LEN + 1];
		struct stat st;
		if (!entry_hash(e->d_name, hash) || fstatat(dirfd(d), e->d_name, &st, 0) < 0)
			continue;
		total += (uint64_t)st.st_size;
		(*count)++;

		if ((keep != NULL && strcmp(hash, keep) == 0) || jobs_using(hash))
			continue;
		if (victim[0] == '\0' || mtime_ns(&st) < victim_time) {
			strcpy(victim, e->d_name);
			victim_time = mtime_ns(&st);
		}
	}
	return total;
}

// deletes least recently used programs until the folder fits in the limit again; keep is the hash just stored, or NULL
void cache_evict(const char *keep) {
	DIR *d = opendir(cache_dir);
	if (d == NULL)
		return;

	for (;;) {
		int count;
		char victim[NAME_MAX + 1];
		uint64_t total = scan(d, keep, &count, victim);
		if (total <= cache_limit)
			break;
		if (victim[0] == '\0') {
			log_line("WARNING: the cache holds %llu KB, over its %llu KB limit, but each program in it was just stored or is in use", (unsigned long long)(total / 1024), (unsigned long long)(cache_limit / 1024));
			break;
		}
		if (unlinkat(dirfd(d), victim, 0) < 0) {
			log_line("Error: cannot evict %s from the cache: %s", victim, strerror(errno));
			break;
		}
		// the name after "<hash>-"
		log_line("Cache over its limit (%llu KB of %llu KB): evicted %s (sha256 %.8s...), the least recently used", (unsigned long long)(total / 1024), (unsigned long long)(cache_limit / 1024), victim + HASH_HEX_LEN + 1, victim);
	}
	closedir(d);
}

// at startup: makes the folder if needed, deletes programs that were still arriving when the worker last
// stopped, and evicts down to the limit, which may be lower than when the folder was filled
bool cache_init(void) {
	const char *dir = getenv("OSN_CACHE_DIR");
	if (dir == NULL || dir[0] == '\0')
		dir = CACHE_DIR;
	snprintf(cache_dir, sizeof(cache_dir), "%s", dir);

	int limit_mb = CACHE_SIZE_MB;
	const char *size = getenv("OSN_CACHE_SIZE_MB");
	if (size != NULL && size[0] != '\0' && !parse_int(size, 1, INT_MAX, &limit_mb)) {
		log_line("Error: OSN_CACHE_SIZE_MB must be a whole number of MB, at least 1 (got '%s')", size);
		return false;
	}
	cache_limit = (uint64_t)limit_mb * 1024 * 1024;

	if (mkdir(cache_dir, 0755) < 0 && errno != EEXIST) {
		log_line("Error: cannot create the cache folder %s: %s", cache_dir, strerror(errno));
		return false;
	}
	DIR *d = opendir(cache_dir);
	if (d == NULL) {
		log_line("Error: cannot open the cache folder %s: %s", cache_dir, strerror(errno));
		return false;
	}

	for (;;) {
		struct dirent *e = readdir(d);
		if (e == NULL)
			break;
		if (strncmp(e->d_name, ".part_", 6) == 0)
			unlinkat(dirfd(d), e->d_name, 0);
	}
	cache_evict(NULL);

	int count;
	char victim[NAME_MAX + 1];
	uint64_t total = scan(d, NULL, &count, victim);
	closedir(d);
	log_line("Program cache: %s (%d programs, %llu KB of its %d MB limit)", cache_dir, count, (unsigned long long)(total / 1024), limit_mb);
	return true;
}

// a job starts from this program, so it's now the most recently used: eviction goes by modification time
void cache_touch(const char *path) {
	utimensat(AT_FDCWD, path, NULL, 0);
}

// the cached copy of a program, whatever name it arrived under; false if there's none
bool cache_find(const char *hash, char *path, size_t path_size) {
	DIR *d = opendir(cache_dir);
	if (d == NULL)
		return false;

	bool found = false;
	for (;;) {
		struct dirent *e = readdir(d);
		if (e == NULL)
			break;
		char h[HASH_HEX_LEN + 1];
		if (entry_hash(e->d_name, h) && strcmp(h, hash) == 0) {
			snprintf(path, path_size, "%s/%s", cache_dir, e->d_name);
			found = true;
			break;
		}
	}
	closedir(d);
	return found;
}

// where a program arrives; it's in the cache folder so that rename() can move it into place
void cache_temp_path(int job_id, char *path, size_t path_size) {
	snprintf(path, path_size, "%s/.part_%d", cache_dir, job_id);
}

// a program that arrived and matched its hash becomes <hash>-<name>; path gets the cached copy. If that hash
// is already there (the same new program was sent for two jobs at once), the one that just arrived is dropped
bool cache_store(const char *temp, const char *hash, const char *name, char *path, size_t path_size) {
	if (cache_find(hash, path, path_size)) {
		unlink(temp);
		return true;
	}
	// cut the name so <hash>-<name> still fits in a file name
	snprintf(path, path_size, "%s/%s-%.*s", cache_dir, hash, NAME_MAX - HASH_HEX_LEN - 1, name);
	if (rename(temp, path) < 0) {
		unlink(temp);
		return false;
	}
	return true;
}

// the job runs its own copy, in its own folder (5A)
bool cache_copy(const char *from, const char *to) {
	int in = open(from, O_RDONLY | O_CLOEXEC);
	if (in < 0)
		return false;
	int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
	if (out < 0) {
		close(in);
		return false;
	}

	bool ok = true;
	uint8_t chunk[65536];
	for (;;) {
		ssize_t n = read(in, chunk, sizeof(chunk));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			ok = false;
			break;
		}
		if (n == 0)
			break;
		if (write_all(out, chunk, (size_t)n) < 0) {
			ok = false;
			break;
		}
	}
	close(in);
	if (close(out) < 0)
		ok = false;
	return ok;
}

// what REGISTER and CACHE_LIST carry: u32 count, then each hash as a str. It reads the folder each time,
// so a file deleted by hand is left out
void cache_put_hashes(struct buf *b) {
	struct buf list;
	buf_init(&list);
	uint32_t count = 0;

	DIR *d = opendir(cache_dir);
	if (d != NULL) {
		for (;;) {
			struct dirent *e = readdir(d);
			if (e == NULL)
				break;
			char hash[HASH_HEX_LEN + 1];
			if (!entry_hash(e->d_name, hash))
				continue;
			// the message must fit in MSG_MAX_PAYLOAD with REGISTER's three numbers and the count (16 bytes);
			// a program left out is just sent in full
			if (16 + list.len + 4 + HASH_HEX_LEN > MSG_MAX_PAYLOAD)
				break;
			buf_put_str(&list, hash);
			count++;
		}
		closedir(d);
	}

	buf_put_u32(b, count);
	buf_put_raw(b, list.data, list.len);
	if (list.failed)
		b->failed = true;
	buf_free(&list);
}

// after storing a new program, so the scheduler knows we have it
void cache_send_list(int sched_fd) {
	struct buf b;
	buf_init(&b);
	cache_put_hashes(&b);
	buf_send(sched_fd, MSG_CACHE_LIST, &b);
	buf_free(&b);
}
