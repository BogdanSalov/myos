// The groups and modes of fstest

#ifndef FSTEST_H
#define FSTEST_H

#include "../common/test.h"

void test_posix_files(void);
void test_links(void);
void test_io(void);
void test_vectors(void);
void test_poll(void);
int mode_flood(int argc, char **argv);
int mode_execfds(int argc, char **argv);

#endif
