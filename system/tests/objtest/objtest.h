// The groups and modes of objtest

#ifndef OBJTEST_H
#define OBJTEST_H

#include "../common/test.h"

void test_handles(void);
void test_handle_fd(void);
void test_inspect(void);
void test_timer(void);
void test_channels(void);
void test_wait_cancel(void);
void test_vmos(void);
void test_process_steps(void);
void test_libsys_helpers(void);
void test_registry(void);
void test_ports(void);
void test_events(void);
void test_tasks(void);
void test_subjects(void);
int mode_hexec(int argc, char **argv);
int mode_htask(int argc, char **argv);
int mode_subject(int argc, char **argv);

#endif
