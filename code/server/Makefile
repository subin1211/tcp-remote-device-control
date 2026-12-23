CC = gcc
CFLAGS = -Wall -lpthread -lwiringPi -ldl

# 경로는 Makefile 위치(code/server) 기준 상대 경로
# exec/에 남아 있는 이전 버전 실행 파일을 덮어쓰거나 섞이지 않도록 build/를 사용한다
EXEC_DIR = ../../build
LIB_DIR = $(EXEC_DIR)/lib
CLIENT_DIR = ../client
# 서버를 바인딩할 주소 (비우면 127.0.0.1). 예: make run BIND=192.0.2.10
BIND =

all: so server client

# 새로 Clone한 환경에는 출력 디렉터리가 없으므로 생성
dirs:
	mkdir -p $(LIB_DIR)

# 서버와 모듈의 함수 원형이 바뀌면 module_abi.h의 버전과 파일 이름의 _v2를 함께 올린다
so: dirs
	$(CC) -shared -fPIC -o $(LIB_DIR)/libled_v2.so \
	led.c -lwiringPi -lpthread
	$(CC) -shared -fPIC -o $(LIB_DIR)/libbuzzer_v2.so \
	buzzer.c -lwiringPi -lpthread
	$(CC) -shared -fPIC -o $(LIB_DIR)/libsensor_v2.so \
	sensor.c -lwiringPi -lpthread
	$(CC) -shared -fPIC -o $(LIB_DIR)/libsegment_v2.so \
	segment.c -lwiringPi -lpthread

server: dirs
	$(CC) -o $(EXEC_DIR)/server main_server.c $(CFLAGS)

client: dirs
	$(CC) -o $(EXEC_DIR)/client \
	$(CLIENT_DIR)/main_client.c -lpthread

# 서버는 실행 파일이 있는 디렉터리의 lib/에서 모듈을 읽는다
run:
	cd $(EXEC_DIR) && sudo ./server $(BIND)

# 이 디렉터리에서 빌드한 서버만 종료한다 (이름이 같은 다른 프로세스는 건드리지 않음)
stop:
	sudo sh stop_server.sh $(EXEC_DIR)/server

log:
	cat $(EXEC_DIR)/server.log

clean:
	rm -f $(EXEC_DIR)/server $(EXEC_DIR)/client $(LIB_DIR)/libled_v2.so \
	$(LIB_DIR)/libbuzzer_v2.so $(LIB_DIR)/libsensor_v2.so $(LIB_DIR)/libsegment_v2.so

.PHONY: all dirs so server client run stop log clean
