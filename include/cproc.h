#ifndef CPROC_H
#define CPROC_H

#include "cerr.h"

#include <stddef.h>
#include <stdio.h>

int cproc_system(const char *cmd);

typedef cerr_t (*cproc_output_fn)(FILE *output, void *user);
cerr_t cproc_run_capture(const char *const argv[], cproc_output_fn read_output, void *user, int *exit_code);

typedef struct cproc_output_share_s cproc_output_share_t;
#define CPROC_OUTPUT_TOKEN_SIZE 128
cerr_t cproc_output_share(cproc_output_share_t **share, char *token, size_t size);
void cproc_output_unshare(cproc_output_share_t *share);

cerr_t cproc_exec_shared(const char *token, const char *const argv[], int *exit_code);

cerr_t cproc_executable_path(char *path, size_t size);

int cproc_getpid(void);
int cproc_gethostname(char *name, size_t len);

const char *cproc_getenv(const char *name);
int cproc_setenv(const char *name, const char *val, int overwrite);
int cproc_unsetenv(const char *name);

int cproc_dlopen(const char *name, void **lib);
int cproc_dlmain(void **lib);
int cproc_dlsym(void *lib, const char *name, void **sym);
int cproc_dlclose(void *lib);

typedef void (*alarm_cb)(int sig);
int cproc_setalarm(alarm_cb cb);

#endif
