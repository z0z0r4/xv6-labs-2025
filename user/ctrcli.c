#include "kernel/types.h"
#include "kernel/ipc.h"
#include "user/user.h"

#define CAP_CTRD    0
#define OP_READ     1
#define OP_WRITE    2

int
main(void)
{
  struct ipc_request_msg req, rmsg;
  struct ipc_reply_msg resp;

  memset(&req, 0, sizeof(req));
  req.tag = OP_READ;
  int rc = ipc_call(CAP_CTRD, &req, &resp);
  printf("[ctrcli pid=%d] OP_READ  -> ipc_rc=%d, svc_status=%d, value=%lu\n",
         getpid(), rc, resp.status, resp.data[0]);

  exit(0);
}
