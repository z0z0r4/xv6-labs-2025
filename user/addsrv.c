#include "kernel/types.h"
#include "kernel/ipc.h"
#include "user/user.h"

#define OP_ADD 1

// 独立服务端程序（类似 fsd）：
// 通过父进程 fork+exec 继承能力表，从 argv[1] 获取只读接收能力槽位号 (srv_cap)
int
main(int argc, char *argv[])
{
  if(argc < 2){
    printf("usage: addsrv <srv_cap>\n");
    exit(1);
  }

  int srv_cap = atoi(argv[1]);
  struct ipc_msg req, rep;

  printf("[addsrv] started on cap=%d (pid=%d)\n", srv_cap, getpid());

  // 持续监听请求；只有当系统中所有 CAP_W 能力都关闭时才返回 EIPC_DEAD 退出
  while(ipc_recv(srv_cap, &req) == EIPC_OK){
    printf("[addsrv] req from client badge=0x%lx: %lu + %lu\n",
           req.badge, req.data[0], req.data[1]);

    memset(&rep, 0, sizeof(rep));
    if(req.tag == OP_ADD){
      rep.tag = EIPC_OK;
      rep.data[0] = req.data[0] + req.data[1];
    } else {
      rep.tag = EIPC_INVAL;
    }

    ipc_reply(req.rcvid, &rep);
  }

  printf("[addsrv] all senders closed, exiting\n");
  ipc_close(srv_cap);
  exit(0);
}
