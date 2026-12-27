#ifndef STRING_H
#define STRING_H

/*
 * Strings, memory and number formatting (kernel/lib/string.c). Where a name is
 * the C library's, so is the meaning
 */

#include <types.h>

// The compiler calls these too (struct copies)
void *memset(void *dest, int c, size_t n);
void *memcpy(void *dest, const void *src, size_t n);
void *memmove(void *dest, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);

size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);     // NULL also for c = 0
char *strcpy(char *dest, const char *src);
char *strcat(char *dest, const char *src);
// Copies as much as fits in size bytes, always with a 0 at the end (size 0: nothing).
// The length of src: >= size if it was cut
size_t strlcpy(char *dest, const char *src, size_t size);
char toupper(char c);                   // ASCII letters
char tolower(char c);

// A decimal number with an optional sign, up to the first other character
int atoi(const char *s);
int vsnprintf(char *str, size_t size, const char *format, va_list args);
int snprintf(char *str, size_t size, const char *format, ...);

#endif
