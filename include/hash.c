#include "common.h"

void hash_hex(const BYTE digest[SHA256_BLOCK_SIZE], char hex[HASH_HEX_LEN + 1]) {
	static const char digits[] = "0123456789abcdef";

	for (int i = 0; i < SHA256_BLOCK_SIZE; i++) {
		hex[2 * i] = digits[digest[i] >> 4];
		hex[2 * i + 1] = digits[digest[i] & 0xf];
	}
	hex[HASH_HEX_LEN] = '\0';
}
