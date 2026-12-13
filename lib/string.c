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

#include <lib/string.h>

void strcpy(char *str, const char *format) {
    while((*str++ = *format++))
        ;
}

void strncpy(char *str, const char *format, size_t len) {
    while(len--) {
        if(*format)
            *str++ = *format++;
        else
            break;
    }
    *str = 0;
}

int strcmp(const char *str1, const char *str2) {
    while(*str1 != '\0') {
        if((*str2 == '\0') || (*str1 > *str2))
            return 1;
        else if(*str2 > *str1)
            return -1;
        str1++;
        str2++;
    }
    if(*str2 != '\0')
        return -1;
    return 0;
}

int strncmp(const char *str1, const char *str2, size_t len) {
    while(len--) {
        if(*str1 != *str2)
            return *(const uint8_t *) str1 - *(const uint8_t *) str2;
        if(*str1 == 0)
            return 0;
        str1++;
        str2++;
    }
    return 0;
}

void memset(void *start, uint32_t val, size_t len) {
    // rdi and rcx are changed by rep stosb: declare them as outputs
    void *d = start;
    size_t n = len;
    asm volatile("rep stosb"
                 : "+D" (d), "+c" (n)
                 : "a" (val)
                 : "flags", "memory");
}

void memcpy(void *dest, const void *src, int size) {
    void *d = dest;
    const void *s = src;
    size_t n = (size > 0) ? (size_t) size : 0;
    asm volatile("rep movsb"
                 : "+D" (d), "+S" (s), "+c" (n)
                 :
                 : "flags", "memory");
}

// Like memcpy, but the areas may overlap (copies backwards when dest is above src)
void *memmove(void *dest, const void *src, size_t n) {
    unsigned char *d = dest;
    const unsigned char *s = src;
    if(d == s || n == 0)
        return dest;
    if(d < s || d >= s + n) {
        asm volatile("rep movsb" : "+D" (d), "+S" (s), "+c" (n) : : "flags", "memory");
    } else {
        d += n - 1;
        s += n - 1;
        asm volatile("std; rep movsb; cld" : "+D" (d), "+S" (s), "+c" (n) : : "flags", "memory");
    }
    return dest;
}

void itoa(int val, char *str, int base) {
    static const char *tokens = "0123456789ABCDEF";
    int flag = 0;
    // Only base 10 is signed: addresses printed in hex are unsigned
    unsigned int uval = (unsigned int) val;
    
    if(base == 10 && val < 0) {
        uval = -(unsigned int) val;
        flag = 1;
    }
    
    int i = 0, n;
    do {
        str[i++] = tokens[uval % base];
        uval /= base;
    } while(uval);
    
    if(flag)
        str[i++] = '-';
    str[i--] = '\0';
    
    char c;
    for(n = 0; n < i; n++, i--) {
        c = str[n];
        str[n] = str[i];
        str[i] = c;
    }
}

/**
 * Unsigned 64 bit number to string
 */
void ultoa(unsigned long val, char *str, int base) {
    static const char *tokens = "0123456789ABCDEF";
    int i = 0;
    do {
        str[i++] = tokens[val % base];
        val /= base;
    } while(val);
    str[i] = '\0';
    for(int n = 0, m = i - 1; n < m; n++, m--) {
        char c = str[n];
        str[n] = str[m];
        str[m] = c;
    }
}

/**
 * Decimal number with an optional sign; stops at the first other character
 */
int atoi(char *str) {
    int n = 0, neg = 0;
    while(*str == ' ')
        str++;
    if(*str == '-' || *str == '+')
        neg = (*str++ == '-');
    while(*str >= '0' && *str <= '9') {
        n = n * 10 + (*str - '0');
        str++;
    }
    return neg ? -n : n;
}

size_t strlen(const char *str) {
    int i = 0;
    while(str[i] != '\0')
        i++;
    return i;
}

char char_at(char *str, size_t pos) {
    if(pos < strlen(str)) {
        return str[pos];
    }
    return NULL;
}

void to_uppercase(char *str, char *format) {
    int i;
    for(i = 0; format[i]; i++)
        str[i] = toupper(format[i]);
    str[i] = '\0';
}

void to_lowercase(char *str, char *format) {
    int i;
    for(i = 0; format[i]; i++)
        str[i] = tolower(format[i]);
    str[i] = '\0';
}

// Only letters change (they used to change any character)
char toupper(char c) {
    return (c >= 'a' && c <= 'z') ? c - 32 : c;
}

char tolower(char c) {
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

/**
 * Formats into str writing at most size bytes (terminator included)
 * Conversions: %c %d %i %u %x %X %p %b %s %%, with "l" for 64 bit values,
 * a width (%8d), left alignment (%-8s) and zero padding (%08x)
 */
#ifndef __MYOS_KERNEL__
/*
 * Floating point for printf (programs only: the kernel doesn't use the FPU).
 * conv 'f': fixed, 'e': exponent, 'g': the shorter of the two (no trailing zeros)
 */
static void fmt_double(double v, int prec, char conv, char *out, int max) {
    int n = 0;
#define OUT(ch) do { if(n < max - 1) out[n++] = (ch); } while(0)
    if(v != v) {
        strcpy(out, "nan");
        return;
    }
    if(v < 0) {
        OUT('-');
        v = -v;
    }
    if(v > 1.7976931348623157e308) {
        out[n] = 0;
        strcat(out, "inf");
        return;
    }
    if(prec < 0)
        prec = 6;
    if(prec > 17)
        prec = 17;
    int exp10 = 0;
    double m = v;
    if(m != 0) {
        while(m >= 10) {
            m /= 10;
            exp10++;
        }
        while(m < 1) {
            m *= 10;
            exp10--;
        }
    }
    int strip = 0;
    if(conv == 'g') {
        if(prec == 0)
            prec = 1;
        if(exp10 < -4 || exp10 >= prec) {
            conv = 'e';
            prec = prec - 1;
        } else {
            conv = 'f';
            prec = prec - 1 - exp10;
        }
        strip = 1;
    }
    if(conv == 'f' && v >= 1e18)
        conv = 'e';     // the integer part doesn't fit in 64 bits
    char digits[64];
    int nd = 0, point;
    if(conv == 'e') {
        // m in [1, 10): round to prec digits after the point
        double r = 0.5;
        for(int i = 0; i < prec; i++)
            r /= 10;
        m += r;
        if(m >= 10) {
            m /= 10;
            exp10++;
        }
        for(int i = 0; i <= prec && nd < 40; i++) {
            int d = (int) m;
            digits[nd++] = '0' + d;
            m = (m - d) * 10;
        }
        point = 1;
    } else {
        double r = 0.5;
        for(int i = 0; i < prec; i++)
            r /= 10;
        v += r;
        uint64_t ip = (uint64_t) v;
        double frac = v - (double) ip;
        char tmp[24];
        int ni = 0;
        do {
            tmp[ni++] = '0' + ip % 10;
            ip /= 10;
        } while(ip);
        for(int i = ni - 1; i >= 0; i--)
            digits[nd++] = tmp[i];
        point = nd;
        for(int i = 0; i < prec && nd < 60; i++) {
            frac *= 10;
            int d = (int) frac;
            digits[nd++] = '0' + d;
            frac -= d;
        }
    }
    if(strip) {
        while(nd > point && digits[nd - 1] == '0')
            nd--;
    }
    for(int i = 0; i < nd; i++) {
        if(i == point)
            OUT('.');
        OUT(digits[i]);
    }
    if(conv == 'e') {
        OUT('e');
        OUT(exp10 < 0 ? '-' : '+');
        int e = exp10 < 0 ? -exp10 : exp10;
        if(e >= 100)
            OUT('0' + e / 100);
        OUT('0' + (e / 10) % 10);
        OUT('0' + e % 10);
    }
    out[n] = 0;
#undef OUT
}
#endif

int vsnprintf(char *str, size_t size, char *format, va_list args) {
    size_t j = 0;
    char buf[72];
    
    if(size == 0)
        return 0;
    
// Appends a character if there is room for it and the terminator
#define PUT(ch) do { if(j + 1 < size) str[j++] = (ch); } while(0)
    
    for(int i = 0; format[i] != '\0'; i++) {
        if(format[i] != '%') {
            PUT(format[i]);
            continue;
        }
        i++;
        int left = 0, zero = 0, width = 0;
        while(format[i] == '-' || format[i] == '0') {
            if(format[i] == '-')
                left = 1;
            else
                zero = 1;
            i++;
        }
        if(format[i] == '*') {          // width from the arguments
            width = va_arg(args, int);
            if(width < 0) {
                left = 1;
                width = -width;
            }
            i++;
        }
        while(format[i] >= '0' && format[i] <= '9')
            width = width * 10 + (format[i++] - '0');
        // Precision: digits after the point (%.2f), at most so many characters (%.5s),
        // %.*s: from the arguments
        int prec = -1;
        if(format[i] == '.') {
            prec = 0;
            i++;
            if(format[i] == '*') {
                prec = va_arg(args, int);
                if(prec < 0)
                    prec = -1;
                i++;
            }
            while(format[i] >= '0' && format[i] <= '9')
                prec = prec * 10 + (format[i++] - '0');
        }
        // 'l' / 'll': 64 bit argument
        int is_long = 0;
        while(format[i] == 'l') {
            is_long = 1;
            i++;
        }
        char *out = buf;
        int neg = 0;
        buf[0] = '\0';
        switch(format[i]) {
            case '\0':
                i--; // '%' at the end of the string
                continue;
            case 'c':
                buf[0] = (char) va_arg(args, int);
                buf[1] = '\0';
                break;
            case 'd':
            case 'i': {
                long v = is_long ? va_arg(args, long) : va_arg(args, int);
                if(v < 0) {
                    neg = 1;
                    ultoa(-(unsigned long) v, buf, 10);
                } else {
                    ultoa(v, buf, 10);
                }
                break;
            }
            case 'u':
                ultoa(is_long ? va_arg(args, unsigned long) : va_arg(args, unsigned int), buf, 10);
                break;
            case 'x':
            case 'X':
                ultoa(is_long ? va_arg(args, unsigned long) : va_arg(args, unsigned int), buf, 16);
                if(format[i] == 'x')
                    for(int k = 0; buf[k]; k++)
                        buf[k] = tolower(buf[k]);
                break;
            case 'p':
                PUT('0');
                PUT('x');
                ultoa((unsigned long) va_arg(args, void *), buf, 16);
                break;
            case 'b':
                ultoa(is_long ? va_arg(args, unsigned long) : va_arg(args, unsigned int), buf, 2);
                break;
            case 's':
                out = (char *) va_arg(args, char *);
                if(out == NULL)
                    out = "(null)";
                zero = 0;
                if(prec >= 0 && (int) strlen(out) > prec) {
                    int k = (prec < (int) sizeof(buf) - 1) ? prec : (int) sizeof(buf) - 1;
                    memcpy(buf, out, k);
                    buf[k] = 0;
                    out = buf;
                }
                break;
#ifndef __MYOS_KERNEL__
            case 'f':
            case 'e':
            case 'g': {
                double v = va_arg(args, double);
                fmt_double(v, prec, format[i], buf, sizeof(buf));
                if(buf[0] == '-') {
                    neg = 1;
                    out = buf + 1;
                }
                break;
            }
#endif
            case '%':
                buf[0] = '%';
                buf[1] = '\0';
                break;
            default:
                buf[0] = '\0';
                break;
        }
        int len = strlen(out) + neg;
        int pad = (width > len) ? width - len : 0;
        if(!left && !zero)
            for(; pad > 0; pad--)
                PUT(' ');
        if(neg)
            PUT('-');
        if(!left && zero)
            for(; pad > 0; pad--)
                PUT('0');
        for(int k = 0; out[k]; k++)
            PUT(out[k]);
        for(; pad > 0; pad--)
            PUT(' ');
    }
#undef PUT
    str[j] = '\0';
    return j;
}

int snprintf(char *str, size_t size, char *format, ...) {
    va_list args;
    va_start(args, format);
    int r = vsnprintf(str, size, format, args);
    va_end(args);
    return r;
}

/**
 * Unbounded version, kept for compatibility: prefer vsnprintf
 */
int vsprintf(char *str, char *format, va_list args) {
    return vsnprintf(str, 0x7FFFFFFF, format, args);
}

char *strchr(const char *str, int c) {
    while(*str) {
        if(*str == c)
            return (char *) str;
        str++;
    }
    return NULL;
}

char *strcat(char *dest, const char *src) {
    char *ret = dest;
    
    while(*dest)
        dest++;
    while((*dest++ = *src++))
        ;
    return ret;
}


char *strrchr(const char *str, int c) {
    const char *last = NULL;
    for(; *str; str++)
        if(*str == c)
            last = str;
    return (char *) last;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = a, *y = b;
    for(size_t i = 0; i < n; i++)
        if(x[i] != y[i])
            return x[i] - y[i];
    return 0;
}
