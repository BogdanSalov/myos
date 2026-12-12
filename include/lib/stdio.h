/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#ifndef STDIO_H
#define STDIO_H

#include "../types.h"

#define EOF         (-1)
#define SEEK_SET    0
#define SEEK_CUR    1
#define SEEK_END    2

#define FILE_BUF    512

/*
 * An open file: fd is the index in the kernel's table of the process.
 * Reads go through a small buffer (fgets reads a pipe or the terminal without
 * seeking back); writes are not buffered, so the output of several programs
 * keeps its order
 */
typedef struct {
    int fd;
    int eof;
    int error;
    int rpos, rlen;         // unread bytes: rbuf[rpos .. rlen)
    char rbuf[FILE_BUF];
} FILE;

// Descriptors 0, 1, 2: the terminal unless the shell redirected them
extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

void printf(char *format, ...);
void scanf(char *format, ...);
int putchar(int c);
int puts(char *s);          // s and a newline
int getchar();              // EOF at the end of the input (Ctrl+D on the terminal)
void perror(char *s);       // "s: text of errno" on stderr

/*
 * Files. Paths are relative to the current directory (see chdir), or absolute
 * like "/hda/dir/file.txt". Modes: "r", "r+", "w", "w+", "a", "a+"
 * ("w" creates or empties the file, "a" creates it and writes at the end),
 * with "b" (ignored), "x" (O_EXCL: fail if it exists), "e" (O_CLOEXEC).
 * On error the functions set errno (strerror / perror give the reason)
 */
FILE *fopen(char *path, char *mode);
FILE *fdopen(int fd);       // a FILE for an open descriptor
int fclose(FILE *f);
size_t fread(void *buf, size_t size, size_t n, FILE *f);
size_t fwrite(void *buf, size_t size, size_t n, FILE *f);
int fgetc(FILE *f);
int fputc(int c, FILE *f);
char *fgets(char *s, int n, FILE *f);
int fputs(char *s, FILE *f);
void fprintf(FILE *f, char *format, ...);
int fseek(FILE *f, long offset, int whence);    // no positions after the end
long ftell(FILE *f);
long fsize(FILE *f);        // size of the file (fstat), -1 on error
void rewind(FILE *f);
int feof(FILE *f);
int ferror(FILE *f);
int remove(const char *path);           // a file or an empty directory
int rename(const char *oldpath, const char *newpath);   // replaces newpath (same filesystem)
int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath);
// RENAME_NOREPLACE (fcntl.h): EEXIST if newpath exists
int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags);

#endif
