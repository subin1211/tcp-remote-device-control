#include <wiringPi.h>
#include <softPwm.h>
#include <stdio.h>
#include "led.h"
#include "module_abi.h"

const int module_abi_version = MODULE_ABI_VERSION;

#define LED_PIN 12      

// 밝기 레벨 (0~100)
#define BRIGHTNESS_MAX  100
#define BRIGHTNESS_MID  50
#define BRIGHTNESS_LOW  20

// GPIO 초기화(wiringPiSetupGpio)는 서버가 먼저 한 번 수행한다
int led_init() {
    // PWM 설정 (초기값 0, 최대 100). 실패하면 0이 아닌 값
    if (softPwmCreate(LED_PIN, 0, 100) != 0) {
        printf("[LED] 소프트웨어 PWM 생성 실패\n");
        return -1;
    }
    printf("[LED] 초기화 완료 (BCM12)\n");
    return 0;
}

void led_on() {
    softPwmWrite(LED_PIN, BRIGHTNESS_MAX);
    printf("[LED] ON\n");
}

void led_off() {
    softPwmWrite(LED_PIN, 0);
    printf("[LED] OFF\n");
}

void led_brightness(int level) {
    switch(level) {
        case 1:
            softPwmWrite(LED_PIN, BRIGHTNESS_LOW);
            printf("[LED] 밝기: 최저 (%d)\n", BRIGHTNESS_LOW);
            break;
        case 2:
            softPwmWrite(LED_PIN, BRIGHTNESS_MID);
            printf("[LED] 밝기: 중간 (%d)\n", BRIGHTNESS_MID);
            break;
        case 3:
            softPwmWrite(LED_PIN, BRIGHTNESS_MAX);
            printf("[LED] 밝기: 최대 (%d)\n", BRIGHTNESS_MAX);
            break;
        default:
            printf("[LED] 잘못된 밝기 레벨\n");
    }
}

void led_cleanup() {
    softPwmWrite(LED_PIN, 0);   // LED OFF
    printf("[LED] 정리 완료\n");
}
