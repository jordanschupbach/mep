#ifndef MEP_JOB_WIN_TEST_CHILD_H
#define MEP_JOB_WIN_TEST_CHILD_H

#ifdef __cplusplus
extern "C" {
#endif

// Returns -1 in the parent test process.
int job_win_test_child(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif
