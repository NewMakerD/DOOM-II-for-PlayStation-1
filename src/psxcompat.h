/* psxcompat.h - small C library additions for the PsyQ runtime (included from doomtype.h) */
#ifndef __PSXCOMPAT__
#define __PSXCOMPAT__

#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory.h>
#include <ctype.h>
#include <stdarg.h>

typedef struct psx_file_s FILE;
#define stderr ((FILE *)0)
#define stdout ((FILE *)0)

int fprintf(FILE *f, const char *fmt, ...);
int vsprintf(char *buf, const char *fmt, va_list ap);
int psx_snprintf(char *buf, int size, const char *fmt, ...);
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, int n);
char *strupr(char *s);

#endif
