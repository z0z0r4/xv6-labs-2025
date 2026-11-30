#include "kernel/types.h"
#include "kernel/ipc.h"
#include "user/user.h"

static void
itoa(int n, char *buf)
{
  char tmp[16];
  int i = 0, j = 0;
  if(n == 0){
    buf[0] = '0';
    buf[1] = 0;
    return;
  }
  while(n > 0){
    tmp[i++] = '0' + (n % 10);
    n /= 10;
  }
  while(i > 0)
    buf[j++] = tmp[--i];
  buf[j] = 0;
}

// 为单个客户端派生带专属 badge 的只写能力，并 fork+exec 启动独立程序 addcli
static void
run_client(int master_ep, uint64 badge, char *a, char *b)
{
  int cli_cap = ipc_cap_mint(master_ep, CAP_W, badge);
  int pid = fork();
  if(pid == 0){
    ipc_close(master_ep); // 子进程绝不能保留主能力，只保留降权后的 cli_cap

    char cap_str[16];
    itoa(cli_cap, cap_str);
    char *argv[] = { "addcli", cap_str, a, b, 0 };
    exec("addcli", argv);
    printf("exec addcli failed\n");
    exit(1);
  }
  ipc_close(cli_cap);
  wait(0);
}

// 启动器（模拟微内核中 init / root task 的角色）：
// 创建匿名 ep，分别降权并通过 fork+exec 注入给两个独立程序 addsrv 和 addcli
int
main(void)
{
  int ep = ipc_ep_create();
  if(ep < 0){
    printf("ipc_ep_create failed: %d\n", ep);
    exit(1);
  }

  // 1. 启动独立服务端程序 addsrv（只授予 CAP_R 接收权限）
  int srv_cap = ipc_cap_mint(ep, CAP_R, 0);
  int srv_pid = fork();
  if(srv_pid == 0){
    ipc_close(ep); // 服务端关闭主能力，仅保留只读 srv_cap

    char cap_str[16];
    itoa(srv_cap, cap_str);
    char *argv[] = { "addsrv", cap_str, 0 };
    exec("addsrv", argv);
    printf("exec addsrv failed\n");
    exit(1);
  }
  ipc_close(srv_cap);

  // 2. 先后启动两个独立的客户端程序 addcli，共享同一个 ep，但各自携带不可伪造的 badge
  run_client(ep, 0x101ULL, "10", "32");
  run_client(ep, 0x102ULL, "100", "23");

  // 3. 关闭最后一个持有 CAP_W 的主能力，触发 addsrv 收到 EIPC_DEAD 并优雅退出
  ipc_close(ep);
  wait(0);
  exit(0);
}
