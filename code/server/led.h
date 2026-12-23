#ifndef LED_H
#define LED_H

int  led_init();        // LED 초기화 (성공 0, 실패 -1)
void led_on();          // LED ON
void led_off();         // LED OFF
void led_brightness(int level);  // 밝기 조절 (1=최저, 2=중간, 3=최대)
void led_cleanup();     // 종료 시 정리

#endif
