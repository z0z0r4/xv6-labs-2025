#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "user/user.h"

char buf[512];

char *seps = " -\r\t\n./,";

void sixfive(int fd) {
    char buf[512];
    int n;
    int in_num = 0;   // 0: 不在数字中, 1: 正在累积数字
    long num = 0;

    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        for (int i = 0; i < n; i++) {
            char c = buf[i];

            if (strchr(seps, c)) {
                if (in_num) {
                    if (num % 5 == 0 || num % 6 == 0) {
                        printf("%ld\n", num);
                    }
                    in_num = 0;
                    num = 0;
                }
            } else if (c >= '0' && c <= '9') {
                in_num = 1;
                num = num * 10 + (c - '0');
            } else {
                in_num = 0;
                num = 0;
            }
        }
    }

    // 处理文件末尾以数字结尾的情况
    if (in_num) {
        if (num % 5 == 0 || num % 6 == 0) {
            printf("%ld\n", num);
        }
    }
}

int main(int argc, char *argv[])
{
    int fd;

    if (argc <= 1)
    {
        fprintf(2, "sixfive: missing file\n");
        exit(1);
    }

    for (int i = 1; i < argc; i++)
    {
        if ((fd = open(argv[i], O_RDONLY)) < 0)
        {
            fprintf(2, "sixfive: cannot open %s\n", argv[i]);
            exit(1);
        }
        sixfive(fd);
        close(fd);
    }

    exit(0);
}
