#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

int main(void)
{
    uint64_t x = UINT64_C(42);
    printf("native clang C: %llu (size_t=%zu)\n", (unsigned long long)x, sizeof(size_t));
    return x != 42;
}
