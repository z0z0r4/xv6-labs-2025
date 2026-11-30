#include "kernel/types.h"
#include "kernel/ipc.h"
#include "user/user.h"

#define CAP_CTRD    0

#define OP_READ     1
#define OP_WRITE    2
#define PERM_READ   (1UL << 0)
#define PERM_WRITE  (1UL << 1)

int
main(int argc, char *argv[])
{
  if(argc < 2){
    printf("[ctrd] usage: ctrd <recv_cap>\n");
    exit(1);
  }

  int recv_cap = atoi(argv[1]);
  uint64 value = 42;
  struct ipc_request_msg req;
  struct ipc_reply_msg rep;

  printf("[ctrd pid=%d] daemon started on cap=%d (init value=%lu)\n",
         getpid(), recv_cap, value);

  while(ipc_recv(recv_cap, &req) == EIPC_OK){
    memset(&rep, 0, sizeof(rep));

    if(req.tag == OP_READ){
      if(req.badge & PERM_READ){
        rep.status = EIPC_OK;
        rep.data[0] = value;
      } else {
        rep.status = EIPC_PERM;
      }
    } else if(req.tag == OP_WRITE){
      if(req.badge & PERM_WRITE){
        value = req.data[0];
        rep.status = EIPC_OK;
        rep.data[0] = value;
      } else {
        rep.status = EIPC_PERM;
      }
    } else {
      rep.status = EIPC_INVAL;
    }

    if(req.rcvid != 0)
      ipc_reply(req.rcvid, &rep);
  }

  ipc_close(recv_cap);
  exit(0);
}
