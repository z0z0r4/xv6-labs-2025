#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/fs.h"
#include "kernel/fcntl.h"
#include "kernel/param.h"

char *
fmtname(char *path)
{
    static char buf[DIRSIZ + 1];
    char *p;

    // Find first character after last slash.
    for (p = path + strlen(path); p >= path && *p != '/'; p--)
        ;
    p++;

    // Return blank-padded name.
    if (strlen(p) >= DIRSIZ)
        return p;
    memmove(buf, p, strlen(p));
    memset(buf + strlen(p), ' ', DIRSIZ - strlen(p));
    buf[sizeof(buf) - 1] = '\0';
    return buf;
}

void find(char *path, char *filename, int enable_exec, char *exec_cmd, int exec_argc, char *exec_argv[])
{
    int fd;
    struct dirent de;
    struct stat st;

    if ((fd = open(path, O_RDONLY)) < 0)
    {
        fprintf(2, "find: cannot open %s\n", path);
        return;
    }

    if (fstat(fd, &st) < 0)
    {
        fprintf(2, "find: cannot stat %s\n", path);
        close(fd);
        return;
    }

    switch (st.type)
    {
    case T_DEVICE:
    case T_FILE:
    {
        char *p;
        for (p = path + strlen(path); *p != '/' && p >= path; p--)
            ;
        p++;

        if (strcmp(p, filename) == 0)
        {
            if (enable_exec)
            {
                int pid = fork();
                if (pid == 0)
                {
                    char *new_exec_argv[MAXARG];
                    int idx;
                    for (idx = 0; idx < exec_argc; idx++)
                    {
                        new_exec_argv[idx] = exec_argv[idx];
                    }

                    new_exec_argv[idx] = path;
                    new_exec_argv[idx + 1] = 0;
                    exec(exec_cmd, new_exec_argv);

                    fprintf(2, "find: exec failed for %s\n", exec_cmd);
                    exit(1);
                }
                else if (pid > 0)
                {
                    wait(0);
                }
                else
                {
                    fprintf(2, "find: fork failed\n");
                }
            }
            else
            {
                printf("%s\n", path);
            }
        }
        break;
    }
    case T_DIR:
        while (read(fd, &de, sizeof(de)) == sizeof(de))
        {
            if (de.inum == 0)
            {
                continue;
            }

            if (strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0)
            {
                continue;
            }

            char child_full_path[512];
            if (strlen(path) + 1 + DIRSIZ + 1 > sizeof(child_full_path))
            {
                fprintf(2, "find: path too long\n");
                continue;
            }
            strcpy(child_full_path, path);
            char *p = child_full_path + strlen(path);
            *p++ = '/';
            memmove(p, de.name, DIRSIZ);
            p[DIRSIZ] = '\0';
            find(child_full_path, filename, enable_exec, exec_cmd, exec_argc, exec_argv);
        }
        break;
    }
    close(fd);
}

int main(int argc, char *argv[])
{
    if (argc < 2)
    {
        fprintf(2, "find: missing path\n");
        exit(1);
    }
    else if (argc < 3)
    {
        fprintf(2, "find: missing filename\n");
        exit(1);
    }

    int enable_exec = 0;
    char *exec_cmd = "";
    char *exec_argv[MAXARG];
    int exec_argc = 0;

    for (int i = 0; i < MAXARG; i++)
    {
        exec_argv[i] = 0;
    }

    if (argc >= 4 && strcmp(argv[3], "-exec") == 0)
    {
        enable_exec = 1;
        
        if (argc >= 5)
        {
            char *cmd_name = argv[4];
            static char cmd_path[512];
            strcpy(cmd_path, "/");
            memmove(cmd_path + strlen(cmd_path), cmd_name, strlen(cmd_name) + 1);
            exec_cmd = cmd_path;

            exec_argv[exec_argc++] = cmd_name;

            for (int i = 5; i < argc; i++)
            {
                exec_argv[exec_argc++] = argv[i];

                // MAXARG - 2 多为后续的 filename 留下空间
                if (exec_argc >= MAXARG - 2)
                {
                    break;
                }
            }

            // NULL 终止
            exec_argv[exec_argc] = 0;
        }
    }

    find(argv[1], argv[2], enable_exec, exec_cmd, exec_argc, exec_argv);
    exit(0);
}
