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

#ifndef STDLIB_H
#define STDLIB_H

#include "../types.h"

// The heap grows when needed (up to 256MB)
void *malloc(size_t len);
void *calloc(size_t n, size_t size);
void *realloc(void *ptr, size_t len);
void free(void *ptr);

// Numbers from text: "3.14", "-2.5e-3", "0x1F", "inf", "nan"
double strtod(const char *s, char **end);
double atof(const char *s);
long strtol(const char *s, char **end, int base);
int abs(int x);

// Environment: "NAME=value" strings (PATH, HOME...), given to the programs started
// with spawn. getenv: the value or NULL; setenv/unsetenv: 0 or -1
extern char **environ;
char *getenv(const char *name);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);

#endif
