#ifndef HASH_H
#define HASH_H

void hash_hex(const BYTE digest[SHA256_BLOCK_SIZE], char hex[HASH_HEX_LEN + 1]);

#endif
