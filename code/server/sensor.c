#include <wiringPi.h>
#include <softPwm.h>
#include <stdio.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>
#include <stdatomic.h>
#include "sensor.h"
#include "module_abi.h"

const int module_abi_version = MODULE_ABI_VERSION;

#define CDS_PIN 10   // BCM10
#define LED_PIN 12   // BCM12

static atomic_int sensor_running = 0;
static pthread_t sensor_thread;
static sensor_send_fn send_message = NULL;  // 서버의 송신 함수

void* sensor_loop(void* arg) {
    (void)arg;
    char msg[64];

    while (sensor_running) {
        int val = digitalRead(CDS_PIN);

        if (val == HIGH) {
            softPwmWrite(LED_PIN, 0);  // LED OFF
            strcpy(msg, "[센서] 밝음 감지 → LED OFF\n");
            printf("%s", msg);
        } else {
            softPwmWrite(LED_PIN, 100);    // LED ON
            strcpy(msg, "[센서] 어두움 감지 → LED ON\n");
            printf("%s", msg);
        }

        // 클라이언트로 센서 값 전송
        if (send_message != NULL) {
            send_message(msg);
        }

        sleep(1);
    }
    return NULL;
}

int sensor_init(sensor_send_fn send_fn) {
    if (send_fn == NULL) return -1;
    pinMode(CDS_PIN, INPUT);
    send_message = send_fn;
    printf("[센서] 초기화 완료\n");
    return 0;
}

void sensor_start() {
    if (sensor_running) {
        printf("[센서] 이미 감시 중\n");
        return;
    }
    sensor_running = 1;
    if (pthread_create(&sensor_thread, NULL, sensor_loop, NULL) != 0) {
        sensor_running = 0;
        printf("[센서] 스레드 생성 실패\n");
        return;
    }
    printf("[센서] 감시 시작\n");
}

void sensor_stop() {
    if (!sensor_running) {
        printf("[센서] 이미 꺼져 있음\n");
        return;
    }
    sensor_running = 0;
    pthread_join(sensor_thread, NULL);
    softPwmWrite(LED_PIN, 0);
    printf("[센서] 감시 종료\n");
}

void sensor_cleanup() {
    sensor_stop();
    printf("[센서] 정리 완료\n");
}
