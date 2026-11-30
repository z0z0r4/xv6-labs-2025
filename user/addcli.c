#include "kernel/types.h"
#include "kernel/ipc.h"
#include "user/user.h"

#define OP_ADD 1

// 独立客户端程序（类似业务 client）：
// 通过父进程 fork+exec 继承能力表，从 argv[1] 获取只写发送能力槽位号 (cli_cap)
int
main(int argc, char *argv[])
{
  if(argc < 4){
    printf("usage: addcli <cli_cap> <a> <b>\n");
    exit(1);
  }

  int cli_cap = atoi(argv[1]);
  uint64 a = atoi(argv[2]);
  uint64 b = atoi(argv[3]);

  struct ipc_msg req, resp;
  memset(&req, 0, sizeof(req));
  req.tag = OP_ADD;
  req.data[0] = a;
  req.data[1] = b;

  int rc = ipc_call(cli_cap, &req, &resp);
  if(rc == EIPC_OK && resp.tag == EIPC_OK){
    printf("[addcli pid=%d] %lu + %lu = %lu\n",
           getpid(), a, b, resp.data[0]);
  } else {
    printf("[addcli pid=%d] ipc_call failed: rc=%d, tag=%ld\n",
           getpid(), rc, (long)resp.tag);
  }

  ipc_close(cli_cap);
  exit(0);
}
