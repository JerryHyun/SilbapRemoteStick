#pragma once
/* What the file commit leaves on the card while a send is open (main/fcommit.c): ~HL* temps in the target folder and
 * the records in the stick's folder. Counted anywhere below root; 0 = nothing left behind. */
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
static inline int stick_leftovers(const char *root) {
    DIR *d = opendir(root); struct dirent *e; int n = 0;
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[1200]; struct stat st;
        snprintf(p, sizeof p, "%s/%s", root, e->d_name);
        if (!strncmp(e->d_name, "~HL", 3) || !strcmp(e->d_name, "RECV.JNL") || !strcmp(e->d_name, "COMMIT.JNL") ||
            !strcmp(e->d_name, "GROW.JNL")) n++;
        else if (!stat(p, &st) && S_ISDIR(st.st_mode)) n += stick_leftovers(p);
    }
    if (d) closedir(d);
    return n;
}
/* The open temp (~HLxxxxx.NEW) in folder abs, or "" */
static inline void stick_temp(const char *abs, char *out, size_t sz) {
    DIR *d = opendir(abs); struct dirent *e;
    out[0] = 0;
    while (d && (e = readdir(d))) if (!strncmp(e->d_name, "~HL", 3) && strstr(e->d_name, ".NEW")) snprintf(out, sz, "%s/%s", abs, e->d_name);
    if (d) closedir(d);
}
