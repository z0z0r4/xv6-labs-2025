#include "kernel/types.h"
#include "kernel/ipc.h"
#include "kernel/irq.h"
#include "user/user.h"

// 客户端发给用户态驱动的 RPC 操作码
#define OP_GET_TICKS   1   // 查询驱动统计的硬件时钟滴答数
#define OP_SLEEP_TICKS 2   // 直接阻塞等待 N 次硬件时钟中断后才返回
#define OP_SHUTDOWN    3   // 通知驱动停用中断、解绑并退出

// 硬件时钟中断映射到驱动 endpoint 的通知位
#define TIMER_IRQ_BIT  (1UL << 0)

struct pending_alarm {
  int active;
  uint64 rcvid;
  uint64 badge;
  uint64 deadline;
};

//
// 用户态时钟驱动进程 (timerd)
//
static void
timer_driver_main(int drv_cap)
{
  if(irq_bind(IRQ_TIMER, drv_cap, TIMER_IRQ_BIT) != EIPC_OK){
    printf("[timerd] irq_bind failed\n");
    exit(1);
  }

  uint64 hw_ticks = 0;
  struct pending_alarm alarms[NIPC_REPLY];
  memset(alarms, 0, sizeof(alarms));

  if(irq_enable(IRQ_TIMER, drv_cap) != EIPC_OK){
    printf("[timerd] irq_enable failed\n");
    exit(1);
  }
  printf("[timerd pid=%d] bound & enabled IRQ %d -> bit 0x%lx, entering event loop\n",
         getpid(), IRQ_TIMER, TIMER_IRQ_BIT);

  struct ipc_msg msg, rep;
  while(ipc_recv(drv_cap, &msg) == EIPC_OK){
    // ---------------- 分支 1：硬件中断异步通知 ----------------
    if(msg.tag == IPC_TAG_NOTIFY){
      if(msg.notify & TIMER_IRQ_BIT){
        hw_ticks++;

        // 扫描所有挂起的定时请求，到期的直接按各自 rcvid 回复唤醒客户端！
        for(int i = 0; i < NIPC_REPLY; i++){
          if(alarms[i].active && hw_ticks >= alarms[i].deadline){
            printf("[timerd] IRQ #%lu: waking client badge=0x%lx (rcvid=0x%lx)\n",
                   hw_ticks, alarms[i].badge, alarms[i].rcvid);
            memset(&rep, 0, sizeof(rep));
            rep.tag = EIPC_OK;
            rep.data[0] = hw_ticks;
            ipc_reply(alarms[i].rcvid, &rep);
            alarms[i].active = 0;
          }
        }

        irq_ack(IRQ_TIMER, drv_cap);
      }
      continue;
    }

    // ---------------- 分支 2：业务客户端同步 RPC ----------------
    memset(&rep, 0, sizeof(rep));
    if(msg.tag == OP_GET_TICKS){
      rep.tag = EIPC_OK;
      rep.data[0] = hw_ticks;
      ipc_reply(msg.rcvid, &rep);
    } else if(msg.tag == OP_SLEEP_TICKS){
      uint64 delay = msg.data[0];
      int idx = -1;
      for(int i = 0; i < NIPC_REPLY; i++){
        if(!alarms[i].active){
          idx = i;
          break;
        }
      }
      if(idx < 0){
        rep.tag = EIPC_NOSPACE;
        ipc_reply(msg.rcvid, &rep);
      } else {
        alarms[idx].active = 1;
        alarms[idx].rcvid = msg.rcvid;
        alarms[idx].badge = msg.badge;
        alarms[idx].deadline = hw_ticks + delay;
        printf("[timerd] queued sleep +%lu ticks from badge=0x%lx (rcvid=0x%lx, deadline=%lu)\n",
               delay, msg.badge, msg.rcvid, alarms[idx].deadline);
        // 注意：这里刻意不调用 ipc_reply！客户端保持阻塞，驱动继续回循环等中断
      }
    } else if(msg.tag == OP_SHUTDOWN){
      printf("[timerd] shutdown requested, disabling & unbinding IRQ (total hw_ticks=%lu)\n",
             hw_ticks);
      rep.tag = EIPC_OK;
      ipc_reply(msg.rcvid, &rep);
      break;
    } else {
      rep.tag = EIPC_INVAL;
      ipc_reply(msg.rcvid, &rep);
    }
  }

  irq_disable(IRQ_TIMER, drv_cap);
  irq_unbind(IRQ_TIMER, drv_cap);
  ipc_close(drv_cap);
  exit(0);
}

static void
spawn_sleep_client(int master_ep, uint64 badge, uint64 sleep_ticks)
{
  int cli_cap = ipc_cap_mint(master_ep, CAP_W, badge);
  if(fork() == 0){
    ipc_close(master_ep);
    struct ipc_msg req, resp;
    memset(&req, 0, sizeof(req));
    req.tag = OP_SLEEP_TICKS;
    req.data[0] = sleep_ticks;

    // 一次阻塞 ipc_call 直达外设完成，无需任何额外的 done_ep！
    if(ipc_call(cli_cap, &req, &resp) == EIPC_OK){
      printf("[client badge=0x%lx] ipc_call(+%lu ticks) returned at hw_ticks=%lu!\n",
             badge, sleep_ticks, resp.data[0]);
    }
    ipc_close(cli_cap);
    exit(0);
  }
  ipc_close(cli_cap);
}

int
main(void)
{
  int drv_ep = ipc_ep_create();
  if(drv_ep < 0){
    printf("ipc_ep_create failed\n");
    exit(1);
  }

  int drv_recv_cap = ipc_cap_mint(drv_ep, CAP_R, 0);
  if(fork() == 0){
    ipc_close(drv_ep);
    timer_driver_main(drv_recv_cap);
  }
  ipc_close(drv_recv_cap);

  // 同时启动两个并发客户端：
  //   - 客户端 0xA01 先请求睡 5 个 tick（后到期）
  //   - 客户端 0xA02 后请求睡 2 个 tick（先到期，验证乱序延迟回复！）
  spawn_sleep_client(drv_ep, 0xA01UL, 5);
  spawn_sleep_client(drv_ep, 0xA02UL, 2);

  // 等待两个客户端都完成阻塞调用退出
  wait(0);
  wait(0);

  // 主控查询最终 tick 数并通知驱动优雅退出
  int ctrl_cap = ipc_cap_mint(drv_ep, CAP_W, 0xA00UL);
  ipc_close(drv_ep);

  struct ipc_msg req, resp;
  memset(&req, 0, sizeof(req));
  req.tag = OP_GET_TICKS;
  ipc_call(ctrl_cap, &req, &resp);
  printf("[ctrl] final driver hw_ticks = %lu\n", resp.data[0]);

  memset(&req, 0, sizeof(req));
  req.tag = OP_SHUTDOWN;
  ipc_call(ctrl_cap, &req, &resp);
  ipc_close(ctrl_cap);

  wait(0);
  printf("[ctrl] drvdemo finished!\n");
  exit(0);
}
