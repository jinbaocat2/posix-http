#ifndef POSIX_AUTH_UTILS_H
#define POSIX_AUTH_UTILS_H

#include <cstddef>

int auth_hash_password_sha256(const char *salt, const char *password, char *out, size_t outLen);

#endif /* POSIX_AUTH_UTILS_H */
