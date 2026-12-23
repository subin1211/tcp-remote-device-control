#ifndef SENSOR_H
#define SENSOR_H

#include "sensor_send.h"

int  sensor_init(sensor_send_fn send_fn);    // 성공 0, 실패 -1
void sensor_start();
void sensor_stop();
void sensor_cleanup();

#endif
