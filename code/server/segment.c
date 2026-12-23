#include <wiringPi.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include "segment.h"
#include <softTone.h>
#include "module_abi.h"

const int module_abi_version = MODULE_ABI_VERSION;

// BCM 번호 기준
#define SEG_A  14
#define SEG_B  15
#define SEG_C  18
#define SEG_D  23

// 부저 핀 (0이 되면 울림)
#define BUZZER_PIN 13  // BCM13

// BCD 코드 (D C B A 순서)
int bcd[10][4] = {
    {0, 0, 0, 0},  // 0
    {0, 0, 0, 1},  // 1
    {0, 0, 1, 0},  // 2
    {0, 0, 1, 1},  // 3
    {0, 1, 0, 0},  // 4
    {0, 1, 0, 1},  // 5
    {0, 1, 1, 0},  // 6
    {0, 1, 1, 1},  // 7
    {1, 0, 0, 0},  // 8
    {1, 0, 0, 1},  // 9
};

static atomic_int seg_running = 0;
static pthread_t seg_thread;
static int seg_joinable = 0;  // join이 필요한 스레드 존재 (명령 처리 스레드만 접근)
static int start_num = 9;  // 시작 숫자

void segment_display(int num) {
    if (num < 0 || num > 9) return;
    digitalWrite(SEG_A, bcd[num][3]);
    digitalWrite(SEG_B, bcd[num][2]);
    digitalWrite(SEG_C, bcd[num][1]);
    digitalWrite(SEG_D, bcd[num][0]);
    printf("[세그먼트] 숫자: %d\n", num);
}

void* segment_loop(void* arg) {
    (void)arg;
    int num = start_num;

    while (seg_running && num >= 0) {
        segment_display(num);

        if (num == 0) {
            // 0 되면 부저 울림
            printf("[세그먼트] 0 도달 → 부저 ON\n");
            softToneWrite(BUZZER_PIN, 1000);
            sleep(2);
            softToneWrite(BUZZER_PIN, 0);
            break;
        }

        sleep(1);
        num--;
    }

    seg_running = 0;
    printf("[세그먼트] 카운트다운 완료\n");
    return NULL;
}

// 끝났거나 멈추라고 한 스레드의 자원 회수
static void segment_join(void) {
    if (seg_joinable) {
        pthread_join(seg_thread, NULL);
        seg_joinable = 0;
    }
}

int segment_init() {
    pinMode(SEG_A, OUTPUT);
    pinMode(SEG_B, OUTPUT);
    pinMode(SEG_C, OUTPUT);
    pinMode(SEG_D, OUTPUT);
    printf("[세그먼트] 초기화 완료\n");
    return 0;
}

void segment_start(int num) {
    if (seg_running) {
        printf("[세그먼트] 이미 실행 중\n");
        return;
    }
    if (num < 0 || num > 9) {
        printf("[세그먼트] 잘못된 숫자\n");
        return;
    }
    segment_join();  // 자연 종료된 이전 카운트다운 회수
    start_num = num;
    seg_running = 1;
    if (pthread_create(&seg_thread, NULL, segment_loop, NULL) != 0) {
        seg_running = 0;
        printf("[세그먼트] 스레드 생성 실패\n");
        return;
    }
    seg_joinable = 1;
    printf("[세그먼트] 카운트다운 시작: %d\n", num);
}

void segment_stop() {
    if (!seg_running) {
        segment_join();
        printf("[세그먼트] 이미 꺼져 있음\n");
        return;
    }
    seg_running = 0;
    segment_join();

    // 세그먼트 끄기
    digitalWrite(SEG_A, 0);
    digitalWrite(SEG_B, 0);
    digitalWrite(SEG_C, 0);
    digitalWrite(SEG_D, 0);
    printf("[세그먼트] 정지\n");
}

void segment_cleanup() {
    segment_stop();
    printf("[세그먼트] 정리 완료\n");
}
