#include <wiringPi.h>
#include <softTone.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include "buzzer.h"
#include "module_abi.h"

const int module_abi_version = MODULE_ABI_VERSION;

#define BUZZER_PIN 13  // BCM13

// 5옥타브 기준으로 주파수 통일 (SOL과 LA 수정)
#define DO  523
#define RE  587
#define MI  659
#define FA  698
#define SOL 784  // 392 -> 784로 수정 (5옥타브)
#define LA  880  // 440 -> 880으로 수정 (5옥타브)
#define SI  988

// 작은별 멜로디 (각 줄당 7개 -> 7개 -> 7개 -> 7개 -> 7개 -> 7개 = 총 42개)
int melody[] = {
    DO, DO, SOL, SOL, LA, LA, SOL,       // 반짝반짝 작은별 (솔~ 이 길어짐)
    FA, FA, MI, MI, RE, RE, DO,          // 아름답게 빛나네 (도~ 가 길어짐)
    
    SOL, SOL, FA, FA, MI, MI, RE,        // 동쪽하늘 은하수 (레~ 가 길어짐)
    SOL, SOL, FA, FA, MI, MI, RE,        // 서쪽하늘 은하수 (레~ 가 길어짐)
    
    DO, DO, SOL, SOL, LA, LA, SOL,       // 반짝반짝 작은별 (솔~ 이 길어짐)
    FA, FA, MI, MI, RE, RE, DO           // 아름답게 빛나네 (도~ 가 길어짐)
};

// 박자 배열 (멜로디 개수와 일치)
int duration[] = {
    4, 4, 4, 4, 4, 4, 8,
    4, 4, 4, 4, 4, 4, 8,
    4, 4, 4, 4, 4, 4, 8,
    4, 4, 4, 4, 4, 4, 8,
    4, 4, 4, 4, 4, 4, 8,
    4, 4, 4, 4, 4, 4, 8
};
int note_count = sizeof(melody) / sizeof(melody[0]);

static atomic_int buzzer_running = 0;
static pthread_t buzzer_thread;

// 멜로디 재생 스레드
void* melody_loop(void* arg) {
    (void)arg;
    while (buzzer_running) {
        for (int i = 0; i < note_count; i++) {
            if (!buzzer_running) break;  // 중간에 OFF 오면 즉시 종료

            softToneWrite(BUZZER_PIN, melody[i]);
            usleep(duration[i] * 200000);  // 박자 조절
            softToneWrite(BUZZER_PIN, 0);
            usleep(50000);  // 음 사이 짧은 간격
        }
        usleep(500000);  // 곡 끝나고 0.5초 쉬고 반복
    }
    softToneWrite(BUZZER_PIN, 0);
    return NULL;
}

int buzzer_init() {
    if (softToneCreate(BUZZER_PIN) != 0) {
        printf("[부저] 톤 생성 실패\n");
        return -1;
    }
    printf("[부저] 초기화 완료\n");
    return 0;
}

void buzzer_on() {
    if (buzzer_running) {
        printf("[부저] 이미 재생 중\n");
        return;
    }
    buzzer_running = 1;
    if (pthread_create(&buzzer_thread, NULL, melody_loop, NULL) != 0) {
        buzzer_running = 0;
        printf("[부저] 스레드 생성 실패\n");
        return;
    }
    printf("[부저] 작은별 재생 시작 \n");
}

void buzzer_off() {
    if (!buzzer_running) {
        printf("[부저] 이미 꺼져 있음\n");
        return;
    }
    buzzer_running = 0;
    pthread_join(buzzer_thread, NULL);
    softToneWrite(BUZZER_PIN, 0);
    printf("[부저] 정지\n");
}

void buzzer_cleanup() {
    buzzer_off();
    printf("[부저] 정리 완료\n");
}
