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

#ifndef STRING_H
#define STRING_H

#include <types.h>

void strcpy(char *str, const char *format);
void strncpy(char *str, const char *format, size_t len);
int strcmp(const char *str1, const char *str2);
int strncmp(const char *str1, const char *str2, size_t len);
// The compiler calls these too (struct copies) and uses the returned pointer
void *memset(void *start, uint32_t val, size_t len);
void *memcpy(void *dest, const void *src, int size);
void *memmove(void *dest, const void *src, size_t n);
void itoa(int val, char *str, int base);
void ultoa(unsigned long val, char *str, int base);
int atoi(char *str);
size_t strlen(const char *str);
char char_at(char *str, size_t pos);
void to_uppercase(char *str, char *format);
void to_lowercase(char *str, char *format);
char toupper(char c);
char tolower(char c);
int vsprintf(char *str, char *format, va_list args);
int vsnprintf(char *str, size_t size, char *format, va_list args);
char *strchr(const char *str, int c);
char *strcat(char *dest, const char *src);
char *strrchr(const char *str, int c);
int memcmp(const void *a, const void *b, size_t n);
char *strstr(const char *haystack, const char *needle);
void *memchr(const void *s, int c, size_t n);
int snprintf(char *str, size_t size, char *format, ...);

#endif
