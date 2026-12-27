// The groups and modes of devtest

#ifndef DEVTEST_H
#define DEVTEST_H

#include "../common/test.h"

void test_input(void);
void test_seat(void);
void test_drivers(void);
void test_audio(void);
int mode_bench(int argc, char **argv);

#endif
