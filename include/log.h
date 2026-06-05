#ifndef POSIX_LOG_H
#define POSIX_LOG_H

#include <stdarg.h>

int log_init(const char *path);
void log_message(const char *fmt, ...);
void log_close(void);

#endif /* POSIX_LOG_H */
