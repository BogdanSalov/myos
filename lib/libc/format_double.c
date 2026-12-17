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

#include <string.h>

/*
 * Floating point for printf (programs only: the kernel doesn't use the FPU).
 * conv 'f': fixed, 'e': exponent, 'g': the shorter of the two (no trailing zeros)
 */
void libc_format_double(double v, int prec, char conv, char *out, int max) {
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
