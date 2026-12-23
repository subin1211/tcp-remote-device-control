#ifndef PROTOCOL_H
#define PROTOCOL_H

// 서버와 클라이언트가 함께 쓰는 통신 규약
// 모든 메시지는 '\n'으로 끝나는 한 줄이다.

#define PORT            9999
#define MAX_CMD_LINE    64      // 명령 한 줄의 최대 길이 (개행 포함)
#define MAX_REPLY_LINE  2048    // 클라이언트가 받는 한 줄의 최대 길이

// 접속 직후 클라이언트가 보내고 서버가 그대로 답하는 확인 줄.
// 이 줄이 맞지 않으면 명령을 주고받지 않는다. 프로토콜이 바뀌면 숫자를 올린다.
#define HELLO_LINE      "HELLO 2"

// 로그 조회 응답의 시작과 끝. 끝 줄이 없으면 전송이 중단된 것이다.
#define LOG_BEGIN_LINE  "===== 명령 실행 기록 ====="
#define LOG_END_LINE    "========================"
#define LOG_ABORT_LINE  "[오류] 로그 읽기 실패: 일부만 전송되었습니다"

#endif
