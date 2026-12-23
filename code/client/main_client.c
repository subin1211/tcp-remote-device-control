#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <signal.h>
#include <pthread.h>
#include <errno.h>
#include <poll.h>
#include <stdatomic.h>
#include "../common/protocol.h"

#define INPUT_SIZE 64
#define HELLO_NOTICE_MS 3000    // 서버 확인 응답이 늦을 때 안내하기까지의 시간

static int sock = -1;
static atomic_int server_closed = 0;    // 수신 스레드가 종료를 감지
static atomic_int quitting = 0;         // 사용자가 종료를 선택

// 시그널 핸들러에서는 async-signal-safe 함수만 사용한다
static void sigint_handler(int sig) {
    (void)sig;
    static const char msg[] = "\n[클라이언트] 종료합니다.\n";
    ssize_t ignored = write(STDOUT_FILENO, msg, sizeof(msg) - 1);
    (void)ignored;
    _exit(0);       // 소켓은 커널이 닫는다
}

// 전부 보내면 0, 실패하면 -1
static int send_all(const char *data, size_t len) {
    while (len > 0) {
        ssize_t n = send(sock, data, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("[오류] 전송 실패");
            return -1;
        }
        data += n;
        len  -= (size_t)n;
    }
    return 0;
}

// 서버 메시지 한 줄 출력. 제어 문자는 터미널에 그대로 내보내지 않는다.
static void print_line(char *line, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)line[i];
        if ((c < 0x20 && c != '\t') || c == 0x7f) line[i] = '?';
    }
    fwrite(line, 1, len, stdout);
    putchar('\n');
}

static void* recv_loop(void* arg) {
    (void)arg;
    char chunk[1024];
    char line[MAX_REPLY_LINE];
    size_t len = 0;
    int too_long = 0;
    int in_log = 0;     // 로그 시작 줄을 받고 끝 줄을 아직 못 받음
    int in_batch = 0;   // 출력 중이며 아직 Select: 를 다시 찍지 않음

    while (1) {
        ssize_t n = recv(sock, chunk, sizeof(chunk), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && !quitting) perror("\n[오류] 수신 실패");
        if (n <= 0) break;

        for (ssize_t i = 0; i < n; i++) {
            if (chunk[i] != '\n') {
                if (len < sizeof(line) - 1) line[len++] = chunk[i];
                else too_long = 1;
                continue;
            }

            line[len] = '\0';
            if (!in_batch) { putchar('\n'); in_batch = 1; }

            if (strcmp(line, LOG_BEGIN_LINE) == 0)
                in_log = 1;
            else if (strcmp(line, LOG_END_LINE) == 0 ||
                     strcmp(line, LOG_ABORT_LINE) == 0)
                in_log = 0;

            print_line(line, len);
            if (too_long) printf("[경고] 너무 긴 줄의 뒷부분을 생략했습니다\n");
            len = 0;
            too_long = 0;
        }

        if (in_batch && !in_log && len == 0) {
            printf("Select: ");
            in_batch = 0;
        }
        fflush(stdout);
    }

    server_closed = 1;
    if (!quitting) {
        if (in_log || len > 0)
            printf("\n[경고] 전송이 중간에 끊겨 내용이 불완전합니다");
        printf("\n[클라이언트] 서버 연결 끊김 (Enter를 누르면 종료)\n");
        fflush(stdout);
    }
    return NULL;
}

// 한 줄을 읽어 앞뒤 공백을 제거한다.
// 성공 0, 너무 긴 입력 -1 (남은 문자는 버림), 입력 종료 -2
static int read_input(char *out, size_t size) {
    char raw[INPUT_SIZE];

    fflush(stdout);
    if (fgets(raw, sizeof(raw), stdin) == NULL) return -2;

    if (strchr(raw, '\n') == NULL && !feof(stdin)) {
        int c;
        while ((c = getchar()) != '\n' && c != EOF);
        return -1;
    }

    char *start = raw + strspn(raw, " \t\r\n");
    size_t len = strlen(start);
    while (len > 0 && strchr(" \t\r\n", start[len - 1])) len--;
    if (len >= size) return -1;

    memcpy(out, start, len);
    out[len] = '\0';
    return 0;
}

// min~max의 한 자리 숫자를 읽는다. 잘못된 입력 -1, 입력 종료 -2
static int read_number(int min, int max) {
    char text[INPUT_SIZE];
    int r = read_input(text, sizeof(text));

    if (r != 0) return r;
    if (strlen(text) != 1 || text[0] < '0' + min || text[0] > '0' + max)
        return -1;
    return text[0] - '0';
}

// 올바른 IP를 입력받아 연결에 성공하면 0, 입력이 끝나면 -1
static int connect_to_server(void) {
    struct sockaddr_in server_addr;
    char server_ip[INPUT_SIZE];
    const char *prompt = "서버 IP 입력: ";

    while (1) {
        printf("%s", prompt);
        int r = read_input(server_ip, sizeof(server_ip));
        if (r == -2) return -1;
        prompt = "서버 IP 다시 입력: ";

        // 서버 주소 설정 및 IP 유효성 검사
        memset(&server_addr, 0, sizeof(server_addr));
        server_addr.sin_family = AF_INET;
        server_addr.sin_port   = htons(PORT);
        if (r != 0 ||
            inet_pton(AF_INET, server_ip, &server_addr.sin_addr) != 1) {
            printf("[오류] 잘못된 IP 주소입니다.\n");
            continue;
        }

        sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            perror("[오류] 소켓 생성 실패");
            return -1;
        }

        printf("[클라이언트] 서버에 연결 중... (%s)\n", server_ip);
        if (connect(sock, (struct sockaddr*)&server_addr,
                    sizeof(server_addr)) == 0) {
            printf("[클라이언트] 서버 연결 성공! (%s)\n", server_ip);
            return 0;
        }
        printf("[오류] 서버 연결 실패!\n");
        close(sock);
        sock = -1;
    }
}

// 확인 줄을 주고받기 전에는 명령을 보내지 않는다. 확인되면 0, 아니면 -1
static int verify_server(void) {
    static const char hello[] = HELLO_LINE "\n";
    char line[sizeof(HELLO_LINE)];
    size_t len = 0;
    int noticed = 0;

    if (send_all(hello, sizeof(hello) - 1) != 0) return -1;

    while (1) {
        // 서버는 한 번에 1개만 처리하므로 앞의 클라이언트가 끝날 때까지 기다릴 수 있다
        struct pollfd p = { .fd = sock, .events = POLLIN };
        int r = poll(&p, 1, noticed ? -1 : HELLO_NOTICE_MS);
        if (r == 0) {
            printf("[클라이언트] 서버 응답 대기 중입니다. 다른 클라이언트가 사용 중이거나 "
                   "이전 버전 서버일 수 있습니다. (중단: Ctrl+C)\n");
            fflush(stdout);
            noticed = 1;
            continue;
        }

        char c;
        ssize_t n = r < 0 ? -1 : recv(sock, &c, 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            printf("[오류] 서버 확인 전에 연결이 끊겼습니다.\n");
            return -1;
        }
        if (c == '\n') {
            line[len] = '\0';
            if (strcmp(line, HELLO_LINE) == 0) return 0;
            break;
        }
        if (len >= sizeof(line) - 1) break;
        line[len++] = c;
    }

    printf("[오류] 호환되지 않는 서버입니다. 클라이언트와 함께 빌드한 서버를 사용하세요.\n");
    return -1;
}

static void print_menu(void) {
    printf("\n[ Device Control Menu ]\n");
    printf("1. LED ON\n");
    printf("2. LED OFF\n");
    printf("3. Set Brightness\n");
    printf("4. BUZZER ON\n");
    printf("5. BUZZER OFF\n");
    printf("6. SENSOR ON\n");
    printf("7. SENSOR OFF\n");
    printf("8. SEGMENT DISPLAY\n");
    printf("9. SEGMENT STOP\n");
    printf("l. 로그 조회\n");
    printf("0. Exit\n");
    printf("Select: ");
}

// 메뉴 입력을 처리해 보낼 명령을 만든다.
// 보낼 명령이 있으면 1, 없으면 0, 종료면 -1
static int build_command(char *cmd, size_t size) {
    char choice[INPUT_SIZE];
    const char *fixed = NULL;
    int r = read_input(choice, sizeof(choice));

    if (r == -2 || server_closed) return -1;
    if (r != 0 || strlen(choice) != 1) {
        printf("[오류] 올바른 메뉴를 선택하세요!\n");
        return 0;
    }

    switch (choice[0]) {
        case '1': fixed = "LED_ON";        break;
        case '2': fixed = "LED_OFF";       break;
        case '3': {
            printf("밝기 선택 (1=최저, 2=중간, 3=최대): ");
            int level = read_number(1, 3);
            if (level == -2) return -1;
            if (level < 0) {
                printf("[오류] 1~3 사이 숫자를 입력하세요!\n");
                return 0;       // 아무것도 보내지 않는다
            }
            snprintf(cmd, size, "LED_BRIGHTNESS %d", level);
            return 1;
        }
        case '4': fixed = "BUZZER_ON";     break;
        case '5': fixed = "BUZZER_OFF";    break;
        case '6': fixed = "SENSOR_ON";     break;
        case '7': fixed = "SENSOR_OFF";    break;
        case '8': {
            printf("숫자 입력 (0~9): ");
            int num = read_number(0, 9);
            if (num == -2) return -1;
            if (num < 0) {
                printf("[오류] 0~9 사이 숫자를 입력하세요!\n");
                return 0;
            }
            snprintf(cmd, size, "SEGMENT_START %d", num);
            return 1;
        }
        case '9': fixed = "SEGMENT_STOP";  break;
        case 'l':
        case 'L': fixed = "LOG_VIEW";      break;
        case '0': return -1;
        default:
            printf("[오류] 올바른 메뉴를 선택하세요!\n");
            return 0;
    }

    snprintf(cmd, size, "%s", fixed);
    return 1;
}

int main(void) {
    // 시그널 처리
    signal(SIGINT, sigint_handler);
    signal(SIGTERM, SIG_IGN);

    printf("=============================\n");
    printf("  TCP 장치 제어 클라이언트\n");
    printf("=============================\n");

    if (connect_to_server() != 0) return 1;
    if (verify_server() != 0) {
        close(sock);
        return 1;
    }

    // 수신 스레드 시작
    pthread_t recv_thread;
    int err = pthread_create(&recv_thread, NULL, recv_loop, NULL);
    if (err != 0) {
        fprintf(stderr, "[오류] 수신 스레드 생성 실패: %s\n", strerror(err));
        close(sock);
        return 1;
    }

    // 메뉴 루프
    int status = 0;
    while (!server_closed) {
        char cmd[MAX_CMD_LINE];

        print_menu();
        int r = build_command(cmd, sizeof(cmd));
        if (r < 0) break;
        if (r == 0) continue;

        char wire[MAX_CMD_LINE + 1];
        int len = snprintf(wire, sizeof(wire), "%s\n", cmd);
        if (send_all(wire, (size_t)len) != 0) {
            status = 1;
            break;
        }
        printf("[클라이언트] 전송: %s\n", cmd);
    }

    printf("[클라이언트] 종료\n");
    quitting = 1;
    shutdown(sock, SHUT_RDWR);
    pthread_join(recv_thread, NULL);
    close(sock);
    return status;
}
