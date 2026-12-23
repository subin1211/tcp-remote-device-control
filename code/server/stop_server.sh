#!/bin/sh
# 사용법: stop_server.sh <서버 실행 파일 경로>
# 지정한 실행 파일로 실행 중인 프로세스에만 SIGTERM을 보내고 종료를 확인한다.
WAIT_SEC=10     # 장치 스레드 회수까지 기다리는 시간

target=$(readlink -f "$1") || { echo "경로를 확인할 수 없습니다: $1" >&2; exit 1; }

# 다시 빌드해 파일이 바뀐 뒤에도 (deleted)가 붙은 이전 실행을 찾는다
is_target() {
    case $(readlink "/proc/$1/exe" 2>/dev/null) in
        "$target"|"$target (deleted)") return 0 ;;
    esac
    return 1
}

pids=
for dir in /proc/[0-9]*; do
    is_target "${dir#/proc/}" && pids="$pids ${dir#/proc/}"
done
if [ -z "$pids" ]; then
    echo "실행 중인 서버가 없습니다: $target" >&2
    exit 1
fi

kill -TERM $pids || exit 1

tries=$((WAIT_SEC * 10))
while [ "$tries" -gt 0 ]; do
    alive=
    for pid in $pids; do
        is_target "$pid" && alive="$alive $pid"
    done
    if [ -z "$alive" ]; then
        echo "서버를 종료했습니다 (PID:$pids)"
        exit 0
    fi
    sleep 0.1
    tries=$((tries - 1))
done

# 장치 정리를 건너뛰지 않도록 SIGKILL은 보내지 않는다
echo "${WAIT_SEC}초 안에 종료되지 않았습니다 (PID:$alive). server.log를 확인하세요." >&2
exit 1
