#ifndef UNDER_SERVER_H
#define UNDER_SERVER_H

#include <sys/select.h>
#include <sys/types.h>
#include <time.h>

extern int server_active;

extern char *term_cwd;
extern char **term_env;
extern int term_envc;
extern char *term_shell;

int underterm_term_main(int, char *[]);
void term_server_cleanup(void);

void term_server_shutdown(void);

int server_main(const char *);
int server_pselect(int, fd_set *, fd_set *, const struct timespec *);
void server_term_exit(int) __attribute__((noreturn));
void server_child_pid(pid_t);
int server_child_gone(void);
int server_child_code(void);

#endif
