#ifndef SEGMENT_H
#define SEGMENT_H

int  segment_init();          // 성공 0, 실패 -1
void segment_start(int num);  // 숫자 받아서 카운트다운
void segment_stop();
void segment_cleanup();

#endif
