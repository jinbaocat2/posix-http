#include "parser.h"
#include <cjson/cJSON.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "log.h"

/* Simple parser registry */
typedef struct ParserEntry {
    ParserFn fn;
    char device_type[32];
    char name[PARSE_NAME_MAX];
    struct ParserEntry *next;
} ParserEntry;

static ParserEntry *g_parsers = NULL;

int parser_register(ParserFn fn, const char *name)
{
    return parser_register_for_type(fn, NULL, name);
}

int parser_register_for_type(ParserFn fn, const char *deviceType, const char *name)
{
    if (!fn) return -1;
    ParserEntry *e = (ParserEntry*)malloc(sizeof(ParserEntry));
    if (!e) return -1;
    e->fn = fn;
    strncpy(e->device_type, deviceType ? deviceType : "", sizeof(e->device_type)-1);
    e->device_type[sizeof(e->device_type)-1] = '\0';
    strncpy(e->name, name ? name : "unnamed", PARSE_NAME_MAX-1);
    e->name[PARSE_NAME_MAX-1] = '\0';
    e->next = g_parsers;
    g_parsers = e;
    log_message("Registered parser: %s%s%s", e->name,
                e->device_type[0] ? " for " : "",
                e->device_type[0] ? e->device_type : "");
    return 0;
}

int parser_try_parse(const uint8_t *buf, size_t buflen, ParseResult *out)
{
    return parser_try_parse_by_type(NULL, buf, buflen, out);
}

int parser_try_parse_by_type(const char *deviceType, const uint8_t *buf, size_t buflen, ParseResult *out)
{
    if (!g_parsers) return 0; // no parsers
    ParserEntry *e = g_parsers;
    while (e) {
        if (deviceType && e->device_type[0] && strcmp(e->device_type, deviceType) != 0) {
            e = e->next;
            continue;
        }
        if (deviceType && !e->device_type[0]) {
            e = e->next;
            continue;
        }
        ParseResult temp;
        memset(&temp, 0, sizeof(temp));
        int rc = e->fn(deviceType, buf, buflen, &temp);
        if (rc == 1) {
            /* parsed */
            strncpy(temp.parser_name, e->name, PARSE_NAME_MAX-1);
            temp.parser_name[PARSE_NAME_MAX-1] = '\0';
            if (out) *out = temp;
            return 1;
        }
        e = e->next;
    }
    return 0; // no parser matched
}

/* Example parser: the existing 10-byte frame with CRC in bytes 8-9 */
static int parser_10byte_crc(const char *deviceType, const uint8_t *buf, size_t buflen, ParseResult *out)
{
    (void)deviceType;
    if (buflen < 10) return 0; // need 10 bytes
    // compute CRC16_MOD over first 8 bytes (local implementation)
    uint8_t i,j;
    uint16_t crc = 0xffff;
    for (i = 0; i < 8; i++) {
        crc ^= (uint16_t)buf[i];
        for (j = 0; j < 8; j++) {
            if (crc & 1) { crc = (crc >> 1) ^ 0xA001; }
            else { crc = (crc >> 1); }
        }
    }
    uint8_t low = (uint8_t)(crc & 0xFF);
    uint8_t high = (uint8_t)((crc >> 8) & 0xFF);
    if (low == buf[8] && high == buf[9]) {
        out->has_sn = 0;
        out->sn = 0;
        out->has_status = 1;
        out->device_code = buf[0];
        out->func_code = buf[1];
        out->status_byte = buf[7];
        snprintf(out->measure_data_json, sizeof(out->measure_data_json),
                 "{\"data1\":%u,\"data2\":%u,\"data3\":%u,\"data4\":%u,\"data5\":%u,\"data6\":%u}",
                 (unsigned int)buf[2], (unsigned int)buf[3], (unsigned int)buf[4],
                 (unsigned int)buf[5], (unsigned int)buf[6], (unsigned int)buf[7]);
        out->consumed = 10;
        return 1;
    }
    return 0;
}

static size_t find_complete_json_object(const uint8_t *buf, size_t buflen, size_t *start_out)
{
    size_t start = 0;
    while (start < buflen && (buf[start] == ' ' || buf[start] == '\t' ||
                              buf[start] == '\r' || buf[start] == '\n')) {
        start++;
    }
    if (start >= buflen || buf[start] != '{') return 0;

    int depth = 0;
    int in_string = 0;
    int escaped = 0;
    for (size_t i = start; i < buflen; ++i) {
        unsigned char ch = buf[i];
        if (in_string) {
            if (escaped) {
                escaped = 0;
            } else if (ch == '\\') {
                escaped = 1;
            } else if (ch == '"') {
                in_string = 0;
            }
            continue;
        }
        if (ch == '"') {
            in_string = 1;
        } else if (ch == '{') {
            depth++;
        } else if (ch == '}') {
            depth--;
            if (depth == 0) {
                size_t end = i + 1;
                while (end < buflen && (buf[end] == ' ' || buf[end] == '\t' ||
                                        buf[end] == '\r' || buf[end] == '\n')) {
                    end++;
                }
                if (start_out) *start_out = start;
                return end;
            }
        }
    }
    return 0;
}

static int add_mapped_value(cJSON *out, cJSON *input, const char *srcKey, const char *dstKey)
{
    cJSON *value = cJSON_GetObjectItem(input, srcKey);
    if (!value || cJSON_IsNull(value)) return 0;
    cJSON *copy = cJSON_Duplicate(value, 1);
    if (!copy) return -1;
    cJSON_AddItemToObject(out, dstKey, copy);
    return 0;
}

static int map_json_measure_data(const char *deviceType, cJSON *input, cJSON **mapped_out)
{
    if (!deviceType || !input || !mapped_out) return -1;
    cJSON *out = cJSON_CreateObject();
    if (!out) return -1;

    if (strcmp(deviceType, "HardnessTester") == 0) {
        add_mapped_value(out, input, "data1", "MAX");
        add_mapped_value(out, input, "data2", "MIN");
        add_mapped_value(out, input, "data3", "result");
        add_mapped_value(out, input, "data4", "AVG");
        add_mapped_value(out, input, "data5", "R");
    } else if (strcmp(deviceType, "TorqueTester") == 0) {
        add_mapped_value(out, input, "data1", "SMD");
        add_mapped_value(out, input, "data2", "result");
    } else if (strcmp(deviceType, "ElectronicScale") == 0) {
        add_mapped_value(out, input, "data1", "result");
    } else if (strcmp(deviceType, "RoughnessTester") == 0) {
        add_mapped_value(out, input, "data1", "\xCE\xBB" "c");
        add_mapped_value(out, input, "data2", "\xCE\xBB" "s");
    } else if (strcmp(deviceType, "MoistureMeter") == 0 ||
               strcmp(deviceType, "TransmittanceMeter") == 0) {
        add_mapped_value(out, input, "data1", "result");
    } else {
        cJSON_Delete(out);
        return 0;
    }

    *mapped_out = out;
    return 1;
}

static int parser_json_measure(const char *deviceType, const uint8_t *buf, size_t buflen, ParseResult *out)
{
    size_t json_start = 0;
    size_t consumed = find_complete_json_object(buf, buflen, &json_start);
    if (consumed == 0) return 0;

    size_t json_len = consumed - json_start;
    while (json_len > 0 && (buf[json_start + json_len - 1] == ' ' ||
                            buf[json_start + json_len - 1] == '\t' ||
                            buf[json_start + json_len - 1] == '\r' ||
                            buf[json_start + json_len - 1] == '\n')) {
        json_len--;
    }

    char *json = (char*)malloc(json_len + 1);
    if (!json) return 0;
    memcpy(json, buf + json_start, json_len);
    json[json_len] = '\0';

    cJSON *input = cJSON_Parse(json);
    free(json);
    if (!input || !cJSON_IsObject(input)) {
        if (input) cJSON_Delete(input);
        return 0;
    }

    cJSON *mapped = NULL;
    int map_rc = map_json_measure_data(deviceType, input, &mapped);
    cJSON_Delete(input);
    if (map_rc != 1 || !mapped) {
        if (mapped) cJSON_Delete(mapped);
        return 0;
    }

    char *measure = cJSON_PrintUnformatted(mapped);
    cJSON_Delete(mapped);
    if (!measure) return 0;

    out->has_sn = 0;
    out->sn = 0;
    out->has_status = 0;
    out->func_code = 0;
    out->status_byte = 0;
    snprintf(out->measure_data_json, sizeof(out->measure_data_json), "%s", measure);
    free(measure);
    out->consumed = consumed;
    return 1;
}

/* register built-in parsers at load time */
__attribute__((constructor)) static void register_builtin_parsers(void)
{
    parser_register_for_type(parser_10byte_crc, "JX-D10", "10byte_crc");
    parser_register_for_type(parser_json_measure, "HardnessTester", "json_measure");
    parser_register_for_type(parser_json_measure, "TorqueTester", "json_measure");
    parser_register_for_type(parser_json_measure, "ElectronicScale", "json_measure");
    parser_register_for_type(parser_json_measure, "RoughnessTester", "json_measure");
    parser_register_for_type(parser_json_measure, "MoistureMeter", "json_measure");
    parser_register_for_type(parser_json_measure, "TransmittanceMeter", "json_measure");
}
