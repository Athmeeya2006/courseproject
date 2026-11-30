#ifndef NET_H
#define NET_H

int net_connect(const struct sched_addr *addr);

int write_all(int fd, const void *buf, size_t n);
int read_all(int fd, void *buf, size_t n);

// payload is malloc'd (NULL when len is 0); the caller frees it
int proto_send(int fd, uint32_t type, const void *payload, size_t len);
int proto_recv(int fd, uint32_t *type, uint8_t **payload, size_t *len);

// builds a payload in network byte order; check failed before sending
struct buf {
	uint8_t *data;
	size_t len;
	size_t cap;
	bool failed;
};

void buf_init(struct buf *b);
void buf_free(struct buf *b);
void buf_put_raw(struct buf *b, const void *p, size_t n); // no length prefix
void buf_put_u32(struct buf *b, uint32_t v);
void buf_put_i32(struct buf *b, int32_t v);
void buf_put_u64(struct buf *b, uint64_t v);
void buf_put_bytes(struct buf *b, const void *p, size_t n);
void buf_put_str(struct buf *b, const char *s);
int buf_send(int fd, uint32_t type, const struct buf *b);

// reads a payload; any overrun sets failed
struct reader {
	const uint8_t *data;
	size_t len;
	size_t pos;
	bool failed;
};

void reader_init(struct reader *r, const uint8_t *data, size_t len);
uint32_t reader_u32(struct reader *r);
int32_t reader_i32(struct reader *r);
uint64_t reader_u64(struct reader *r);
size_t reader_bytes(struct reader *r, const uint8_t **out);
bool reader_str(struct reader *r, char *dst, size_t dst_size);

#endif
