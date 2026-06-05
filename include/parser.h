#ifndef POSIX_PARSER_H
#define POSIX_PARSER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PARSE_NAME_MAX 64

typedef struct {
    int has_sn; /* 0/1 */
    uint32_t sn; /* valid if has_sn */
    int has_status; /* 0/1 */
    int device_code;
    uint8_t func_code;
    uint8_t status_byte;
    char parser_name[PARSE_NAME_MAX];
    char measure_data_json[512];
    /* consumed bytes from buffer */
    size_t consumed;
} ParseResult;

typedef int (*ParserFn)(const char *deviceType, const uint8_t *buf, size_t buflen, ParseResult *out);

int parser_register(ParserFn fn, const char *name);
int parser_register_for_type(ParserFn fn, const char *deviceType, const char *name);
int parser_try_parse(const uint8_t *buf, size_t buflen, ParseResult *out);
int parser_try_parse_by_type(const char *deviceType, const uint8_t *buf, size_t buflen, ParseResult *out);

#ifdef __cplusplus
}
#endif

#endif /* POSIX_PARSER_H */
