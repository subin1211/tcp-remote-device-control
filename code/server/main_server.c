#define _GNU_SOURCE     // ppoll()

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <wiringPi.h>
#include <softTone.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/wait.h>
#include "../common/protocol.h"
#include "sensor_send.h"
#include "module_abi.h"

#define DEFAULT_BIND     "127.0.0.1"    // 기본값은 로컬 접속만 허용
#define SEND_STALL_MS    5000           // 1바이트도 못 보내는 상태를 견디는 시간 (짧은 응답은 전체 기한)
#ifndef LOG_SEND_DEADLINE_MS
#define LOG_SEND_DEADLINE_MS 60000      // 로그 응답 전체의 전송 기한
#endif
#define STOP_CHECK_MS    100            // 전송 대기 중 종료 요청을 확인하는 간격
#define START_TIMEOUT_MS 10000          // 데몬이 준비를 마쳐야 하는 시간
#define START_OK         '+'            // 자식이 부모에게 보내는 시작 성공 표시
#define DEVICE_COUNT     4
#define LOG_FILE         "server.log"
#define CMD_LOG          "cmd_log.txt"

// 함수 포인터 선언
int  (*led_init)(void);
void (*led_on)(void);
void (*led_off)(void);
void (*led_brightness)(int);
void (*led_cleanup)(void);

int  (*buzzer_init)(void);
void (*buzzer_on)(void);
void (*buzzer_off)(void);
void (*buzzer_cleanup)(void);

int  (*sensor_init)(sensor_send_fn);
void (*sensor_start)(void);
void (*sensor_stop)(void);
void (*sensor_cleanup)(void);

int  (*segment_init)(void);
void (*segment_start)(int);
void (*segment_stop)(void);
void (*segment_cleanup)(void);

// 클라이언트 소켓과 송신 잠금.
// 명령 처리 스레드와 센서 스레드가 같은 소켓에 쓰므로 반드시 잠그고 보낸다.
static int             g_client_fd = -1;
static pthread_mutex_t g_send_lock = PTHREAD_MUTEX_INITIALIZER;

static atomic_int g_stop = 0;   // 여러 스레드가 읽는다
static sigset_t g_wait_mask;    // ppoll() 동안에만 종료 시그널을 받는다
static int g_start_fd = -1;     // 시작 결과를 부모에게 알리는 파이프

// ---------------------------------------------------------------- 종료 처리

static void on_stop_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

// 스레드를 만들기 전에 호출해야 장치 스레드도 시그널을 막은 상태로 생성된다
static int setup_signals(void) {
    struct sigaction sa;
    sigset_t block;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT,  &sa, NULL) < 0 ||
        sigaction(SIGTERM, &sa, NULL) < 0 ||
        signal(SIGPIPE, SIG_IGN) == SIG_ERR)    // 끊긴 소켓에 써도 서버가 죽지 않게 한다
        return -1;

    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    int err = pthread_sigmask(SIG_BLOCK, &block, &g_wait_mask);
    if (err != 0) { errno = err; return -1; }
    sigdelset(&g_wait_mask, SIGINT);
    sigdelset(&g_wait_mask, SIGTERM);
    return 0;
}

static int stop_requested(void) {
    sigset_t pending;
    if (g_stop) return 1;
    // 데이터가 계속 들어와 핸들러가 실행되지 못한 경우까지 확인
    sigpending(&pending);
    return sigismember(&pending, SIGINT) == 1 ||
           sigismember(&pending, SIGTERM) == 1;
}

// 읽을 수 있으면 1, 종료 요청이나 오류면 0
static int wait_readable(int fd) {
    struct pollfd p = { .fd = fd, .events = POLLIN };

    while (!stop_requested()) {
        int r = ppoll(&p, 1, NULL, &g_wait_mask);
        if (r > 0) return !stop_requested();
        if (r < 0 && errno != EINTR) {
            perror("[오류] poll 실패");
            return 0;
        }
    }
    return 0;
}

// ------------------------------------------------------------------ 송신

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);    // 시스템 시각 변경의 영향을 받지 않는다
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

// fd로 전부 보내면 0. 종료 요청, 기한(deadline) 초과, 소켓 오류면 -1.
// send()에서 멈추지 않도록 non-blocking으로 보내고 짧게 나눠 기다린다.
// 종료 시그널은 모든 스레드에서 막혀 있으므로 stop_requested()의 sigpending()으로 확인한다.
static int send_until(int fd, const char *data, size_t len, long long deadline) {
    long long last_progress = now_ms();

    while (len > 0) {
        long long now = now_ms();
        const char *reason = NULL;

        if (stop_requested())                          reason = "종료 요청";
        else if (now >= deadline)                      reason = "전체 전송 기한 초과";
        else if (now - last_progress >= SEND_STALL_MS) reason = "수신 쪽이 받지 않음";
        if (reason != NULL) {
            printf("[서버] 전송 취소: %s\n", reason);
            return -1;
        }

        ssize_t n = send(fd, data, len, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            data += n;
            len  -= (size_t)n;
            last_progress = now_ms();
            continue;
        }
        if (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            perror("[서버] 전송 실패");
            return -1;
        }

        struct pollfd p = { .fd = fd, .events = POLLOUT };
        poll(&p, 1, STOP_CHECK_MS);
    }
    return 0;
}

// g_send_lock을 잡은 상태에서 호출. 전부 보내면 0, 실패하면 -1
static int send_locked(const char *data, size_t len, long long deadline) {
    if (g_client_fd < 0) return -1;
    if (send_until(g_client_fd, data, len, deadline) == 0) return 0;

    // 줄이 잘린 상태로 계속 쓰지 않도록 연결을 끊는다
    shutdown(g_client_fd, SHUT_RDWR);
    g_client_fd = -1;
    return -1;
}

static void send_line(const char *line) {
    pthread_mutex_lock(&g_send_lock);
    long long deadline = now_ms() + SEND_STALL_MS;
    if (send_locked(line, strlen(line), deadline) == 0)
        send_locked("\n", 1, deadline);
    pthread_mutex_unlock(&g_send_lock);
}

// 센서 모듈에 넘기는 송신 함수 (msg는 '\n'으로 끝난다)
static void send_sensor_message(const char *msg) {
    pthread_mutex_lock(&g_send_lock);
    send_locked(msg, strlen(msg), now_ms() + SEND_STALL_MS);
    pthread_mutex_unlock(&g_send_lock);
}

static void set_client(int fd) {
    pthread_mutex_lock(&g_send_lock);
    g_client_fd = fd;
    pthread_mutex_unlock(&g_send_lock);
}

// ------------------------------------------------------------------ 로그

#define OPEN_BAD_TYPE (-2)      // 일반 파일이 아님 (링크, 디렉터리, FIFO, 장치 파일)

// 로그는 일반 파일만 읽고 쓴다. 열 때 멈추지 않으며 링크를 따라가지 않는다.
static int open_regular(const char *path, int flags, struct stat *st) {
    int fd = open(path, flags | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return errno == ELOOP || errno == EISDIR || errno == ENXIO ? OPEN_BAD_TYPE : -1;

    if (fstat(fd, st) < 0 || !S_ISREG(st->st_mode)) {
        close(fd);
        return OPEN_BAD_TYPE;
    }
    return fd;
}

// 명령어 로그 기록 함수. 기록에 실패해도 server.log에 남기고 장치 명령은 계속 처리한다.
void write_cmd_log(const char* cmd) {
    struct stat st;
    int fd = open_regular(CMD_LOG, O_WRONLY | O_APPEND | O_CREAT, &st);
    if (fd == OPEN_BAD_TYPE) {
        printf("[서버] 로그 기록 실패: %s 는 일반 파일이 아닙니다\n", CMD_LOG);
        return;
    }
    if (fd < 0) {
        perror("[서버] 로그 파일 열기 실패");
        return;
    }

    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    char time_str[32] = "?";
    if (t != NULL)
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", t);

    char entry[sizeof(time_str) + MAX_CMD_LINE + 8];
    int len = snprintf(entry, sizeof(entry), "[%s] %s\n", time_str, cmd);
    ssize_t n;
    do {
        n = write(fd, entry, (size_t)len);
    } while (n < 0 && errno == EINTR);

    if (n < 0)        perror("[서버] 로그 기록 실패");
    else if (n < len) printf("[서버] 로그 기록 실패: 일부만 저장됨\n");
    if (close(fd) < 0)
        perror("[서버] 로그 저장 실패");
}

// 로그를 고정 크기 조각으로 나눠 보낸다 (파일 크기와 무관하게 메모리 사용량 일정)
static void send_cmd_log(void) {
    struct stat st;
    int fd = open_regular(CMD_LOG, O_RDONLY, &st);

    if (fd == OPEN_BAD_TYPE) {
        send_line("[오류] 로그 파일을 읽을 수 없습니다");
        return;
    }
    if (fd < 0) {
        send_line(errno == ENOENT ? "로그 없음"
                                  : "[오류] 로그 파일을 열 수 없습니다");
        return;
    }

    // 전송이 끝날 때까지 잠가 센서 메시지가 로그 중간에 섞이지 않게 한다
    pthread_mutex_lock(&g_send_lock);

    // 느리게라도 계속 받는 클라이언트가 서버를 무한정 점유하지 않도록 전체 기한을 둔다
    long long deadline = now_ms() + LOG_SEND_DEADLINE_MS;
    int ok = send_locked(LOG_BEGIN_LINE "\n", strlen(LOG_BEGIN_LINE "\n"), deadline) == 0;
    off_t remaining = st.st_size;       // 조회 시점의 크기까지만 전송
    char chunk[4096];
    char last = '\n';

    while (ok && remaining > 0) {
        size_t want = sizeof(chunk);
        if ((off_t)want > remaining) want = (size_t)remaining;

        ssize_t n = read(fd, chunk, want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;              // 읽기 실패 또는 파일이 줄어듦

        ok = send_locked(chunk, (size_t)n, deadline) == 0;
        last = chunk[n - 1];
        remaining -= n;
    }

    if (ok) {
        const char *tail = remaining == 0 ? LOG_END_LINE "\n"
                                          : LOG_ABORT_LINE "\n";
        if (last != '\n') send_locked("\n", 1, deadline);
        ok = send_locked(tail, strlen(tail), deadline) == 0;
    }

    pthread_mutex_unlock(&g_send_lock);
    close(fd);

    if (!ok)                 printf("[서버] 로그 전송 중단\n");
    else if (remaining != 0) printf("[서버] 로그 읽기 실패\n");
    else                     printf("[서버] 로그 전송 완료\n");
}

// ------------------------------------------------------------------ 명령 처리

// "이름 N" 형식이고 N이 [min, max]의 한 자리 숫자면 N, 아니면 -1
static int command_value(const char *line, const char *name, int min, int max) {
    size_t len = strlen(name);

    if (strncmp(line, name, len) != 0 || line[len] != ' ') return -1;
    const char *arg = line + len + 1;
    if (arg[0] < '0' || arg[0] > '9' || arg[1] != '\0') return -1;

    int value = arg[0] - '0';
    return (value >= min && value <= max) ? value : -1;
}

static void handle_command(const char *line, size_t len) {
    // 출력 가능한 ASCII만 허용 (NUL, 제어 문자 거부)
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)line[i] < 0x20 || (unsigned char)line[i] > 0x7e) {
            printf("[서버] 잘못된 문자가 포함된 명령 거부\n");
            send_line("[오류] 잘못된 명령입니다");
            return;
        }
    }

    printf("[서버] 받은 명령: %s\n", line);
    write_cmd_log(line);  // 명령어 로그 기록

    int value;
    if      (strcmp(line, "LED_ON") == 0)
        led_on();
    else if (strcmp(line, "LED_OFF") == 0)
        led_off();
    else if ((value = command_value(line, "LED_BRIGHTNESS", 1, 3)) >= 0)
        led_brightness(value);
    else if (strcmp(line, "BUZZER_ON") == 0)
        buzzer_on();
    else if (strcmp(line, "BUZZER_OFF") == 0)
        buzzer_off();
    else if (strcmp(line, "SENSOR_ON") == 0)
        sensor_start();
    else if (strcmp(line, "SENSOR_OFF") == 0)
        sensor_stop();
    else if ((value = command_value(line, "SEGMENT_START", 0, 9)) >= 0)
        segment_start(value);
    else if (strcmp(line, "SEGMENT_STOP") == 0)
        segment_stop();
    else if (strcmp(line, "LOG_VIEW") == 0)
        send_cmd_log();
    else
        send_line("[오류] 알 수 없는 명령이거나 값이 잘못되었습니다");
}

static void reject_client(int fd) {
    static const char msg[] =
        "[오류] 호환되지 않는 클라이언트입니다. 서버와 함께 빌드한 클라이언트를 사용하세요\n";

    printf("[서버] 호환되지 않는 클라이언트 거부\n");
    send_until(fd, msg, sizeof(msg) - 1, now_ms() + SEND_STALL_MS);
}

// 연결이 끝날 때까지 수신 바이트를 '\n' 단위로 잘라 처리한다.
// 첫 줄은 HELLO_LINE이어야 한다. 확인되기 전에는 어떤 명령도 실행하지 않는다.
static void serve_client(int fd) {
    static const char hello[] = HELLO_LINE;
    int greeted = 0;
    char line[MAX_CMD_LINE];
    size_t len = 0;
    int too_long = 0;   // 긴 줄은 다음 '\n'까지 버린다
    char chunk[256];

    while (wait_readable(fd)) {
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            perror("[서버] 수신 실패");
            break;
        }

        for (ssize_t i = 0; i < n && !stop_requested(); i++) {
            // 개행을 보내지 않는 이전 클라이언트는 첫 글자부터 걸러낸다
            if (!greeted) {
                if (chunk[i] != '\n') {
                    if (len >= sizeof(hello) - 1 || chunk[i] != hello[len]) {
                        reject_client(fd);
                        return;
                    }
                    line[len++] = chunk[i];
                    continue;
                }
                if (len != sizeof(hello) - 1) {
                    reject_client(fd);
                    return;
                }
                if (send_until(fd, HELLO_LINE "\n", sizeof(HELLO_LINE "\n") - 1,
                               now_ms() + SEND_STALL_MS) != 0)
                    return;
                set_client(fd);     // 이 시점부터 센서 메시지를 보낸다
                greeted = 1;
                len = 0;
                continue;
            }

            if (chunk[i] == '\n') {
                if (too_long) {
                    printf("[서버] 너무 긴 명령 거부\n");
                    send_line("[오류] 명령이 너무 깁니다");
                } else {
                    line[len] = '\0';
                    handle_command(line, len);
                }
                len = 0;
                too_long = 0;
            } else if (!too_long) {
                if (len < sizeof(line) - 1) line[len++] = chunk[i];
                else too_long = 1;
            }
        }
    }
    // 개행 없이 끊긴 마지막 조각은 실행하지 않는다
}

// ------------------------------------------------------------------ 시작

// 자식: 시작 실패 이유를 부모에게 알리고 종료한다
static void start_failed(const char *why) {
    char msg[200];

    fprintf(stderr, "[오류] 서버 시작 실패: %s\n", why);
    int len = snprintf(msg, sizeof(msg), "-%s", why);
    if (len >= (int)sizeof(msg)) len = sizeof(msg) - 1;
    if (write(g_start_fd, msg, (size_t)len) != len)
        perror("[오류] 시작 결과 전달 실패");     // 부모는 파이프가 닫히는 것으로도 실패를 안다
    exit(1);
}

static void start_failed_errno(const char *what) {
    char why[160];
    snprintf(why, sizeof(why), "%s: %s", what, strerror(errno));
    start_failed(why);
}

// 부모: 자식의 준비가 끝날 때까지 기다려 종료 상태를 정한다
static int wait_for_start(pid_t pid, int fd) {
    char msg[200];
    size_t len = 0;
    int stuck = 0;
    long long deadline = now_ms() + START_TIMEOUT_MS;

    while (len < sizeof(msg) - 1) {
        long long left = deadline - now_ms();
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = left > 0 ? poll(&p, 1, (int)left) : 0;
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { stuck = 1; break; }

        ssize_t n = read(fd, msg + len, sizeof(msg) - 1 - len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;                  // 자식이 알리지 않고 종료함
        len += (size_t)n;
        if (msg[0] == START_OK) {
            printf("[Daemon] 서버 시작됨 (PID: %d)\n", pid);
            close(fd);
            return 0;
        }
    }
    msg[len] = '\0';
    close(fd);

    // 초기화에서 멈춘 자식은 종료 시그널을 처리하지 못하므로 강제로 끝낸다
    if (stuck) kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
        ;                                   // 자식이 자원을 놓은 뒤에 반환한다

    const char *why = len > 1 ? msg + 1
                    : stuck   ? "초기화 시간 초과"
                              : "초기화 중 서버 프로세스가 종료됨";
    fprintf(stderr, "[Daemon] 서버 시작 실패: %s (server.log 확인)\n", why);
    return 1;
}

// Daemon 함수. 자식에서만 반환하며, 부모는 자식의 시작 결과를 받아 종료한다.
void daemonize(const char* exec_dir) {
    pid_t pid;
    int pipefd[2];

    if (pipe(pipefd) < 0) { perror("pipe 실패"); exit(1); }

    fflush(NULL);
    pid = fork();
    if (pid < 0) { perror("fork 실패"); exit(1); }
    if (pid > 0) {
        close(pipefd[1]);
        exit(wait_for_start(pid, pipefd[0]));
    }

    close(pipefd[0]);
    g_start_fd = pipefd[1];

    if (setsid() < 0) start_failed_errno("setsid 실패");

    // 실행파일 위치로 작업 디렉토리 설정
    if (chdir(exec_dir) < 0) start_failed_errno("chdir 실패");

    // 표준 입출력 /dev/null로 리다이렉트
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0) start_failed_errno("/dev/null 열기 실패");
    if (dup2(fd, STDIN_FILENO) < 0) start_failed_errno("표준 입력 연결 실패");
    if (fd > STDERR_FILENO) close(fd);

    // 로그 파일로 출력 리다이렉트
    struct stat st;
    int log_fd = open_regular(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND, &st);
    if (log_fd == OPEN_BAD_TYPE) start_failed("server.log 가 일반 파일이 아님");
    if (log_fd < 0) start_failed_errno("server.log 열기 실패");
    if (dup2(log_fd, STDOUT_FILENO) < 0 || dup2(log_fd, STDERR_FILENO) < 0)
        start_failed_errno("출력 연결 실패");
    if (log_fd > STDERR_FILENO) close(log_fd);
}

// ------------------------------------------------------------------ 장치

// 순서대로 초기화하고 성공한 장치 수를 돌려준다. 실패하면 *why에 이유를 남긴다.
static int init_devices(const char **why) {
    // WIRINGPI_CODES가 있으면 GPIO 초기화에 실패해도 wiringPiSetupGpio()가 0을 돌려줄 수 있다.
    // 지워 두면 wiringPi가 실패 시 프로세스를 종료하고, 부모가 이를 시작 실패로 보고한다.
    unsetenv("WIRINGPI_CODES");

    if (wiringPiSetupGpio() < 0) { *why = "GPIO 초기화 실패";       return 0; }
    if (led_init() != 0)         { *why = "LED 초기화 실패";        return 0; }
    if (buzzer_init() != 0)      { *why = "부저 초기화 실패";       return 1; }
    if (segment_init() != 0)     { *why = "7세그먼트 초기화 실패";  return 2; }
    if (sensor_init(send_sensor_message) != 0) {
        *why = "센서 초기화 실패";
        return 3;
    }
    return DEVICE_COUNT;
}

// 초기화에 성공한 장치만 역순으로 정리 (센서는 LED를 제어하므로 LED보다 먼저 멈춘다)
static void cleanup_devices(int ready) {
    if (ready >= 4) sensor_cleanup();
    if (ready >= 3) segment_cleanup();
    if (ready >= 2) buzzer_cleanup();
    if (ready >= 1) {
        led_cleanup();
        usleep(20000);      // softPwm 스레드가 0 출력을 반영할 시간
    }
}

// 실행파일이 있는 디렉토리의 절대경로
static int find_exec_dir(char *dir, size_t size) {
    ssize_t n = readlink("/proc/self/exe", dir, size - 1);
    if (n < 0) return -1;
    dir[n] = '\0';

    char *slash = strrchr(dir, '/');
    if (slash == NULL) return -1;
    *slash = '\0';
    return 0;
}

static void *load_library(const char *dir, const char *name) {
    char path[PATH_MAX + 64];
    snprintf(path, sizeof(path), "%s/lib/%s", dir, name);

    void *lib = dlopen(path, RTLD_NOW);
    if (lib == NULL) {
        fprintf(stderr, "[오류] .so 파일 로드 실패: %s\n", dlerror());
        exit(1);
    }

    // 함수 이름이 같아도 원형이 다르면 오동작하므로 모듈의 버전을 먼저 확인
    const int *abi = dlsym(lib, "module_abi_version");
    if (abi == NULL || *abi != MODULE_ABI_VERSION) {
        fprintf(stderr, "[오류] 호환되지 않는 모듈: %s (서버와 함께 다시 빌드하세요)\n", path);
        exit(1);
    }
    return lib;
}

static void *load_symbol(void *lib, const char *name) {
    void *sym = dlsym(lib, name);
    if (sym == NULL) {
        fprintf(stderr, "[오류] 함수 연결 실패: %s (%s)\n", name, dlerror());
        exit(1);
    }
    return sym;
}

static int open_server_socket(const char *bind_ip) {
    struct sockaddr_in addr;
    int one = 1;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(PORT);
    if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "[오류] 잘못된 바인딩 주소: %s\n", bind_ip);
        exit(1);
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("[오류] 소켓 생성 실패"); exit(1); }

    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0)
        perror("[경고] SO_REUSEADDR 설정 실패");
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("[오류] bind 실패");
        close(fd);
        exit(1);
    }
    if (listen(fd, 5) < 0) {
        perror("[오류] listen 실패");
        close(fd);
        exit(1);
    }
    // accept()가 멈춰 종료 요청을 놓치지 않도록 non-blocking으로 둔다
    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
        perror("[오류] fcntl 실패");
        close(fd);
        exit(1);
    }
    return fd;
}

int main(int argc, char *argv[]) {
    // server.log에 바로 기록되도록 줄 단위 버퍼링 (첫 출력 전에 설정)
    setvbuf(stdout, NULL, _IOLBF, 0);

    // 표준 입출력이 닫힌 채 실행돼도 소켓·파이프가 0~2번을 차지하지 않게 한다
    int null_fd;
    do {
        null_fd = open("/dev/null", O_RDWR);
    } while (null_fd >= 0 && null_fd <= STDERR_FILENO);
    if (null_fd > STDERR_FILENO) close(null_fd);

    if (argc > 2) {
        fprintf(stderr, "사용법: %s [바인딩할 IPv4 주소]\n", argv[0]);
        return 1;
    }
    const char *bind_ip = argc == 2 ? argv[1] : DEFAULT_BIND;

    char exec_path[PATH_MAX];
    if (find_exec_dir(exec_path, sizeof(exec_path)) < 0) {
        perror("[오류] 실행파일 위치 확인 실패");
        return 1;
    }

    // 라이브러리와 소켓은 데몬화 전에 준비해 실패가 터미널에 보이게 한다
    // 파일 이름의 _v2는 이전 서버가 새 모듈을 읽지 못하게 한다
    void *led_lib     = load_library(exec_path, "libled_v2.so");
    void *buzzer_lib  = load_library(exec_path, "libbuzzer_v2.so");
    void *sensor_lib  = load_library(exec_path, "libsensor_v2.so");
    void *segment_lib = load_library(exec_path, "libsegment_v2.so");

    // 함수 연결
    led_init       = load_symbol(led_lib,     "led_init");
    led_on         = load_symbol(led_lib,     "led_on");
    led_off        = load_symbol(led_lib,     "led_off");
    led_brightness = load_symbol(led_lib,     "led_brightness");
    led_cleanup    = load_symbol(led_lib,     "led_cleanup");

    buzzer_init    = load_symbol(buzzer_lib,  "buzzer_init");
    buzzer_on      = load_symbol(buzzer_lib,  "buzzer_on");
    buzzer_off     = load_symbol(buzzer_lib,  "buzzer_off");
    buzzer_cleanup = load_symbol(buzzer_lib,  "buzzer_cleanup");

    sensor_init    = load_symbol(sensor_lib,  "sensor_init");
    sensor_start   = load_symbol(sensor_lib,  "sensor_start");
    sensor_stop    = load_symbol(sensor_lib,  "sensor_stop");
    sensor_cleanup = load_symbol(sensor_lib,  "sensor_cleanup");

    segment_init   = load_symbol(segment_lib, "segment_init");
    segment_start  = load_symbol(segment_lib, "segment_start");
    segment_stop   = load_symbol(segment_lib, "segment_stop");
    segment_cleanup= load_symbol(segment_lib, "segment_cleanup");

    int server_fd = open_server_socket(bind_ip);

    // Daemon화
    daemonize(exec_path);
    printf("[서버] .so 파일 로드 완료\n");

    // 장치 스레드 생성 전에 설정
    if (setup_signals() != 0) start_failed_errno("시그널 설정 실패");

    // wiringPi·장치 초기화
    const char *why = NULL;
    int ready = init_devices(&why);
    if (why == NULL && stop_requested()) why = "시작 중 종료 요청";
    if (why != NULL) {
        cleanup_devices(ready);
        close(server_fd);
        start_failed(why);
    }

    printf("[서버] 클라이언트 기다리는 중... (%s:%d)\n", bind_ip, PORT);

    // 준비를 마친 뒤에야 부모가 성공을 보고한다
    char ok = START_OK;
    if (write(g_start_fd, &ok, 1) != 1)
        perror("[경고] 시작 결과 전달 실패");
    close(g_start_fd);
    g_start_fd = -1;

    // 클라이언트 반복 접속 허용
    while (wait_readable(server_fd)) {
        int client_fd = accept(server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED)
                continue;
            perror("[서버] accept 실패");
            if (errno == EBADF || errno == EINVAL || errno == ENOTSOCK)
                break;
            sleep(1);   // 자원 부족 등 일시적 오류: 바쁜 반복 방지
            continue;
        }

        printf("[서버] 클라이언트 연결됨!\n");

        serve_client(client_fd);    // 접속 확인을 마치면 안에서 set_client()

        // 센서 스레드가 닫힌 번호에 쓰지 않도록 먼저 해제한 뒤 닫는다
        set_client(-1);
        close(client_fd);
        printf("[서버] 클라이언트 연결 끊김\n");
    }

    printf("[서버] 종료 중\n");
    cleanup_devices(DEVICE_COUNT);

    dlclose(led_lib);
    dlclose(buzzer_lib);
    dlclose(sensor_lib);
    dlclose(segment_lib);

    close(server_fd);
    printf("[서버] 종료 완료\n");
    return 0;
}
