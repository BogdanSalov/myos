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

#include <arch/x86_64/hal.h>
#include <mm/memory.h>
#include <shared/string.h>

#define cpuid(in, a, b, c, d) asm volatile("cpuid": "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (in));

char *get_cpu_vendor() {
    int eax, ebx, ecx, edx;
    char *v = (char *) kmalloc(sizeof(char) * 32);
    if(v == NULL)
        return NULL;
    strcpy(v, "unknown");
    
    cpuid(0, eax, ebx, ecx, edx);
    
    switch(ebx) {
		case 0x756e6547:
	        strcpy(v, "Intel");
	        break;
	    case 0x68747541:
	        strcpy(v, "AMD");
	        break;
	}
	return v;
}



/*
 * Obtain cryptographic random bytes from the CPU's conditioned RDRAND source.
 *
 * This intentionally has no timestamp, TSC, or pseudo-random fallback: those
 * are not suitable for WPA nonces. Callers must handle failure and must not
 * continue a security protocol with predictable bytes.
 */
int cpu_random_bytes(void *buffer, size_t length) {
    if(buffer == NULL && length != 0U)
        return -1;
    if(length == 0U)
        return 0;

    uint32_t eax, ebx, ecx, edx;
    cpuid(0, eax, ebx, ecx, edx);
    if(eax < 1U)
        goto unavailable;
    cpuid(1, eax, ebx, ecx, edx);
    if((ecx & (1U << 30)) == 0U)
        goto unavailable;

    uint8_t *out = (uint8_t *)buffer;
    size_t remaining = length;
    while(remaining != 0U) {
        uint64_t value = 0U;
        unsigned char ready = 0U;
        for(unsigned attempt = 0; attempt < 10U; attempt++) {
            asm volatile("rdrand %0; setc %1"
                         : "=&r"(value), "=qm"(ready) : : "cc");
            if(ready)
                break;
        }
        if(!ready)
            goto failed;

        size_t take = remaining < sizeof(value) ? remaining : sizeof(value);
        memcpy(out, &value, take);
        out += take;
        remaining -= take;
        value = 0U;
    }
    return 0;

failed:
    memset(buffer, 0, length);
    return -2;

unavailable:
    memset(buffer, 0, length);
    return -1;
}
