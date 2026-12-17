#pragma once
/* A folder as the card, a fake USB host and the real disk gate, for host programs that run the protocol over
 * store_fs + fsops: test_applink.c (scripted sessions) and applink_host.c (tools/applink-cli loopback). */
#include <stdbool.h>
#include <stdint.h>
#include "proto_cmd.h"

extern char fd_root[256];
extern uint32_t fd_now, fd_gen;
extern int fd_detaches, fd_attaches;
extern bool fd_attached;

/* A fresh card: dir = NULL makes a temp folder (removed at the next fd_boot), else that folder is used as it is.
 * Creates the stick's hidden tmp folder and EMB/Embf when missing; binds the file part of *s. */
void fd_boot(pc_store_t *s, const char *dir);
void fd_host_write(void);               /* the machine wrote just now (quiet window starts) */
bool fd_exists(const char *rel);
int  fd_count_tmp(void);                /* entries in the stick's tmp folder */
void fd_touch(const char *rel, const char *text);
