#ifndef BUZZER_H
#define BUZZER_H

int  buzzer_init();     // 성공 0, 실패 -1
void buzzer_on();
void buzzer_off();
void buzzer_cleanup();

#endif
