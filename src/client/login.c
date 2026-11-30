#include "client.h"

bool login_prompt_username(char *out) {
	char line[256];

	while (true) {
		printf("Username: ");
		fflush(stdout);

		if (fgets(line, sizeof(line), stdin) == NULL)
			return false;

		size_t len = strlen(line);
		if (len > 0 && line[len - 1] == '\n')
			line[len - 1] = '\0';

		if (username_valid(line)) {
			strcpy(out, line);
			return true;
		}

		printf("Invalid username. Use 1-%d letters, digits, '_', '-' or '.'.\n", USERNAME_MAX_LEN);
	}
}

// sends the username and waits for the scheduler to accept it
bool login_hello(int fd, const char *username) {
	struct buf b;

	buf_init(&b);
	buf_put_str(&b, username);
	int rc = buf_send(fd, MSG_HELLO, &b);
	buf_free(&b);
	if (rc < 0)
		return false;

	uint32_t type;
	uint8_t *payload;
	size_t len;
	if (proto_recv(fd, &type, &payload, &len) < 0)
		return false;
	free(payload);
	return type == MSG_HELLO_OK;
}
