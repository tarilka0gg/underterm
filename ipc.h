#ifndef UNDER_IPC_H
#define UNDER_IPC_H

#include <stdint.h>

#define UTERM_IPC_MAGIC 0x55545253u
#define UTERM_IPC_REPLY 0x55545252u

#define UTERM_IPC_NOWAIT     1u
#define UTERM_IPC_CLIENT_ENV 2u

#define UTERM_IPC_MAXREQ  (4u * 1024u * 1024u)
#define UTERM_IPC_MAXARG  4096u
#define UTERM_IPC_MAXENV  65536u
#define UTERM_IPC_MAXSTR  (1024u * 1024u)

#endif
