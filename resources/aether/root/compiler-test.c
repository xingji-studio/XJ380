#include <stdio.h>

static unsigned char zero_initialized[1024 * 1024];

int main(void)
{
    for (unsigned long i = 0; i < sizeof(zero_initialized); i++)
    {
        if (zero_initialized[i] != 0)
        {
            printf("BSS corruption at byte %lu: %u\n", i, zero_initialized[i]);
            return 1;
        }
    }

    FILE *sparse = fopen("/root/compiler-sparse-test.tmp", "wb");
    if (sparse == NULL)
    {
        puts("failed to create sparse-write test file");
        return 2;
    }
    int sparse_status = fseek(sparse, 4096, SEEK_SET);
    if (sparse_status == 0 && fputc(0x5a, sparse) == EOF) sparse_status = -1;
    if (fclose(sparse) != 0) sparse_status = -1;
    if (sparse_status != 0)
    {
        puts("sparse write failed");
        return 3;
    }

    puts("compiler, BSS, and sparse-write tests passed");
    return 0;
}
