#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Small end-to-end workload covering malloc, calloc, realloc, and free hooks. */
int main(void) {
    puts("MemScope allocation demo");

    char *first = malloc(128);

    if (!first) {
        return 1;
    }

    memset(first, 'A', 128);

    int *numbers = calloc(100, sizeof(int));

    if (!numbers) {
        free(first);
        return 1;
    }

    char *resized = realloc(first, 512);

    if (!resized) {
        /* realloc failure leaves first valid, so both original allocations can be released. */
        free(first);
        free(numbers);
        return 1;
    }

    first = resized;

    puts("malloc: 128 bytes");
    puts("calloc: 400 bytes");
    puts("realloc: 512 bytes");

    free(first);
    free(numbers);

    puts("all alocations released.");

    return 0;
}