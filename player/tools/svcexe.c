#include <stdio.h>
#include <sys/stat.h>

int main(void)
{
    struct stat st;
    if (stat("/proc/self/exe", &st) != 0)
        return 1;
    printf("exe %llu %llu\n", (unsigned long long)st.st_dev, (unsigned long long)st.st_ino);
    return 0;
}
