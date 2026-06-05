#ifndef POSIX_MQTT_H
#define POSIX_MQTT_H

#include "devices.h"
#include <stdint.h>

int mqtt_start(const char *broker, int port, const char *username, const char *password);
void mqtt_publish_device(int deviceCode, const Device *snapshot, uint8_t statusByte);
void mqtt_stop(void);

#endif /* POSIX_MQTT_H */
