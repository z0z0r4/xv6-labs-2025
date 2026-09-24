#include "kernel/types.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
  int upt = uptime();
  int pid = getpid();
  printf("Hello, I am process %d. Uptime: %d ticks\n", pid, upt);
  exit(0);
}
