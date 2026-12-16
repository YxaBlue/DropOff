#ifndef DROPOFF_HASH_H
#define DROPOFF_HASH_H

#include <stdio.h>

#define SHA256_DIGEST_LEN 32

/* Calculate the SHA-256 of an open file from its beginning. Returns 0, or -1 on error. */
int hash_file(FILE *file, unsigned char digest[SHA256_DIGEST_LEN]);

#endif /* DROPOFF_HASH_H */
