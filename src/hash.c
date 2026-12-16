#include "hash.h"

#include <openssl/evp.h>
#include <stdio.h>

int hash_file(FILE *file, unsigned char digest[SHA256_DIGEST_LEN])
{
    if (fseek(file, 0, SEEK_SET) != 0) {
        perror("Unable to seek file for SHA-256");
        return -1;
    }

    EVP_MD_CTX *context = EVP_MD_CTX_new();
    if (context == NULL) {
        fprintf(stderr, "Unable to allocate SHA-256 context.\n");
        return -1;
    }

    int success = EVP_DigestInit_ex(context, EVP_sha256(), NULL) == 1;

    /* Hash the file piece by piece so large files do not need much memory */
    unsigned char buffer[16384];
    while (success) {
        size_t count = fread(buffer, 1, sizeof(buffer), file);
        if (ferror(file)) {
            perror("Unable to read file for SHA-256");
            EVP_MD_CTX_free(context);
            return -1;
        }
        if (count == 0)
            break;

        success = EVP_DigestUpdate(context, buffer, count) == 1;
    }

    unsigned int length = 0;
    if (success)
        success = EVP_DigestFinal_ex(context, digest, &length) == 1 && length == SHA256_DIGEST_LEN;

    EVP_MD_CTX_free(context);
    if (!success) {
        fprintf(stderr, "Unable to calculate SHA-256 checksum.\n");
        return -1;
    }

    return 0;
}
