#ifndef POSIX_BACKEND_API_H
#define POSIX_BACKEND_API_H

#ifdef __cplusplus
extern "C" {
#endif

int backend_api_start(int port);
int backend_api_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* POSIX_BACKEND_API_H */
