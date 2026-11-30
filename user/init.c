// init: The initial user-level program

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/spinlock.h"
#include "kernel/sleeplock.h"
#include "kernel/fs.h"
#include "kernel/file.h"
#include "kernel/ipc.h"
#include "user/user.h"
#include "kernel/fcntl.h"

#define CAP_CTRD   0
#define PERM_READ  (1UL << 0)

char *argv[] = { "sh", 0 };

static void
start_ctrd_daemon(void)
{
  int ep = ipc_ep_create();
  if(ep < 0){
    printf("init: ipc_ep_create failed\n");
    return;
  }

  // 派生只读接收能力给 ctrd 守护进程
  int srv_cap = ipc_cap_mint(ep, CAP_R, 0);
  int pid = fork();
  if(pid < 0){
    printf("init: fork ctrd failed\n");
    ipc_close(srv_cap);
    ipc_close(ep);
    return;
  }
  if(pid == 0){
    ipc_close(ep); // 守护进程不能保留全权主能力
    char cap_str[4];
    cap_str[0] = '0' + srv_cap;
    cap_str[1] = 0;
    char *dargv[] = { "ctrd", cap_str, 0 };
    exec("ctrd", dargv);
    printf("init: exec ctrd failed\n");
    exit(1);
  }
  ipc_close(srv_cap);

  // 把降权后的只读客户端能力精准落到槽位 0
  int tmp_grant = ipc_cap_mint(ep, CAP_W | CAP_GRANT, 0);
  ipc_close(ep); // 释放槽位 0，并丢弃全权主能力
  int cli_cap = ipc_cap_mint(tmp_grant, CAP_W, PERM_READ);
  ipc_close(tmp_grant);

  if(cli_cap != CAP_CTRD)
    printf("init: warning: ctrd client cap landed on %d instead of %d\n",
           cli_cap, CAP_CTRD);
}

int
main(void)
{
  int pid, wpid;

  if(open("console", O_RDWR) < 0){
    mknod("console", CONSOLE, 0);
    open("console", O_RDWR);
  }
  dup(0);  // stdout
  dup(0);  // stderr

  start_ctrd_daemon();

  for(;;){
    printf("init: starting sh\n");
    pid = fork();
    if(pid < 0){
      printf("init: fork failed\n");
      exit(1);
    }
    if(pid == 0){
      exec("sh", argv);
      printf("init: exec sh failed\n");
      exit(1);
    }

    for(;;){
      // this call to wait() returns if the shell exits,
      // or if a parentless process exits.
      wpid = wait((int *) 0);
      if(wpid == pid){
        // the shell exited; restart it.
        break;
      } else if(wpid < 0){
        printf("init: wait returned an error\n");
        exit(1);
      } else {
        // it was a parentless process; do nothing.
      }
    }
  }
}
