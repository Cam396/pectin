// The host sees only the file-backed instruction span selected by fileset.py.
#include "a76.h"
#include <stdio.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error The host converter requires a little-endian build
#endif

int main(void) {
    uint32_t words[4096];
    for (;;) {
        const size_t n = fread(words, 1, sizeof words, stdin);
        if (!n) return ferror(stdin) || fflush(stdout) != 0;
        if (n % sizeof *words) return 2;
        for (size_t i = 0; i < n / sizeof *words; ++i)
            words[i] = a76_instruction(words[i], kernel_image);
        if (fwrite(words, 1, n, stdout) != n) return 3;
    }
}
