#ifndef MODULE_ABI_H
#define MODULE_ABI_H

// 서버와 장치 라이브러리 사이의 함수 원형 버전.
// 원형이 바뀌면 숫자를 올려 서버가 다른 버전의 .so를 거부하게 한다.
#ifndef MODULE_ABI_VERSION
#define MODULE_ABI_VERSION 2
#endif

#endif
