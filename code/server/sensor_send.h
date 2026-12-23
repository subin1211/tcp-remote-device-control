#ifndef SENSOR_SEND_H
#define SENSOR_SEND_H

// 센서 메시지('\n'으로 끝남)를 보내는 함수. 서버가 구현해 센서 모듈에 넘긴다.
typedef void (*sensor_send_fn)(const char *msg);

#endif
