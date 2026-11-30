#include "kernel/types.h"
#include "kernel/ipc.h"
#include "kernel/irq.h"
#include "user/user.h"

#define ASSERT_EQ(actual, expected, msg) do { \
  long _a = (long)(actual); \
  long _e = (long)(expected); \
  if(_a != _e) { \
    printf("FAIL [%s:%d] %s: got %ld, expected %ld\n", __FILE__, __LINE__, msg, _a, _e); \
    exit(1); \
  } \
} while(0)

// 1. Test capability rights enforcement and unforgeable badge stamping
static void
test_cap_permissions_and_badge(void)
{
  printf("[1/8] testing capability rights & unforgeable badges... ");

  int master = ipc_ep_create();
  if(master < 0){
    printf("FAIL: ipc_ep_create returned %d\n", master);
    exit(1);
  }

  // Mint send-only capability with badge 0xCAFE1234
  int send_only = ipc_cap_mint(master, CAP_W, 0xCAFE1234ULL);
  if(send_only < 0){
    printf("FAIL: ipc_cap_mint failed %d\n", send_only);
    exit(1);
  }

  struct ipc_request_msg m;
  memset(&m, 0, sizeof(m));

  // send_only lacks CAP_R and CAP_GRANT
  ASSERT_EQ(ipc_recv(send_only, &m), EIPC_PERM, "recv on CAP_W-only cap");
  ASSERT_EQ(ipc_cap_mint(send_only, CAP_W, 1), EIPC_PERM, "mint without CAP_GRANT");

  // Mint recv+grant capability, verify it cannot escalate to CAP_W
  int rg_cap = ipc_cap_mint(master, CAP_R | CAP_GRANT, 0);
  ASSERT_EQ(ipc_cap_mint(rg_cap, CAP_W, 0), EIPC_PERM, "privilege escalation blocked");
  ASSERT_EQ(ipc_close(rg_cap), EIPC_OK, "close rg_cap");

  int pid = fork();
  if(pid == 0){
    ipc_close(master);
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = IPC_TAG_NOTIFY;
    ASSERT_EQ(ipc_send(send_only, &req), EIPC_INVAL, "spoofed IPC_TAG_NOTIFY rejected");

    req.tag = 42;
    req.badge = 0xDEADBEEFULL; // Attempt to forge badge!
    req.notify = 0xFEEDFACEULL; // Attempt to forge notify bits!
    req.data[0] = 999;
    ASSERT_EQ(ipc_send(send_only, &req), EIPC_OK, "child ipc_send");
    ipc_close(send_only);
    exit(0);
  }

  ipc_close(send_only);
  ASSERT_EQ(ipc_recv(master, &m), EIPC_OK, "parent ipc_recv");
  ASSERT_EQ(m.tag, 42, "received tag");
  ASSERT_EQ(m.badge, 0xCAFE1234ULL, "kernel overwrote forged badge");
  ASSERT_EQ(m.notify, 0, "kernel cleared forged notify field");
  ASSERT_EQ(m.data[0], 999, "received payload");

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "child exit status");
  ASSERT_EQ(ipc_close(master), EIPC_OK, "close master");
  printf("OK\n");
}

// 2. Test synchronous rendezvous (both slow/fast paths) & sender EOF
static void
test_sync_send_recv_eof(void)
{
  printf("[2/8] testing sync send/recv & no-sender EOF... ");

  int master = ipc_ep_create();
  int recv_only = ipc_cap_mint(master, CAP_R, 0);
  int send_only = ipc_cap_mint(master, CAP_W, 0x77);
  ipc_close(master); // Drop master so send_refs == 1 (send_only), recv_refs == 1 (recv_only)

  int pid = fork();
  if(pid == 0){
    ipc_close(recv_only);
    struct ipc_request_msg msg;
    memset(&msg, 0, sizeof(msg));

    // Message 1: receiver likely already waiting (fast path)
    pause(2);
    msg.tag = 1;
    msg.data[0] = 0xAAAA;
    ASSERT_EQ(ipc_send(send_only, &msg), EIPC_OK, "send 1");

    // Message 2: sender sends immediately (slow path)
    msg.tag = 2;
    msg.data[0] = 0xBBBB;
    ASSERT_EQ(ipc_send(send_only, &msg), EIPC_OK, "send 2");

    // Closing last CAP_W should trigger EIPC_DEAD (EOF) on receiver
    ipc_close(send_only);
    exit(0);
  }

  ipc_close(send_only);
  struct ipc_request_msg rmsg;
  ASSERT_EQ(ipc_recv(recv_only, &rmsg), EIPC_OK, "recv 1");
  ASSERT_EQ(rmsg.tag, 1, "msg 1 tag");
  ASSERT_EQ(rmsg.data[0], 0xAAAA, "msg 1 data");

  pause(2);
  ASSERT_EQ(ipc_recv(recv_only, &rmsg), EIPC_OK, "recv 2");
  ASSERT_EQ(rmsg.tag, 2, "msg 2 tag");
  ASSERT_EQ(rmsg.data[0], 0xBBBB, "msg 2 data");

  // Next recv must observe EIPC_DEAD once child closes last CAP_W
  ASSERT_EQ(ipc_recv(recv_only, &rmsg), EIPC_DEAD, "recv EOF after last sender closes");
  ipc_close(recv_only);

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "child status");
  printf("OK\n");
}

// 3. Test multi-client concurrent RPC against a single ipc_reply_recv server
static void
test_concurrent_rpc(void)
{
  printf("[3/8] testing 4-client concurrent RPC (ipc_call + ipc_reply_recv)... ");

  const int NCLIENTS = 4;
  const int NITER = 150;
  const uint64 OP_ADD_MUL = 10;
  const uint64 OP_STOP = 99;

  int srv_ep = ipc_ep_create();
  int srv_recv = ipc_cap_mint(srv_ep, CAP_R, 0);

  // Fork server process
  int srv_pid = fork();
  if(srv_pid == 0){
    ipc_close(srv_ep);
    struct ipc_request_msg req;
    struct ipc_reply_msg rep;
    uint64 prev_rcvid = 0;
    for(;;){
      int rc = ipc_reply_recv(srv_recv, prev_rcvid, prev_rcvid ? &rep : 0, &req);
      if(rc < 0){
        printf("server reply_recv error: %d\n", rc);
        exit(1);
      }
      if(req.tag == OP_STOP){
        memset(&rep, 0, sizeof(rep));
        rep.status = EIPC_OK;
        rep.data[0] = 0x55AA;
        ASSERT_EQ(ipc_reply(req.rcvid, &rep), EIPC_OK, "final shutdown reply");
        break;
      }
      ASSERT_EQ(req.tag, OP_ADD_MUL, "server expected OP_ADD_MUL");
      memset(&rep, 0, sizeof(rep));
      rep.status = EIPC_OK;
      rep.data[0] = (req.data[0] + req.data[1]) * req.badge;
      rep.data[1] = req.badge;
      prev_rcvid = req.rcvid;
    }
    ipc_close(srv_recv);
    exit(0);
  }
  ipc_close(srv_recv);

  // Fork 4 concurrent clients, each stamped with its own unforgeable badge
  for(int c = 0; c < NCLIENTS; c++){
    uint64 badge = 100 + c;
    int cli_cap = ipc_cap_mint(srv_ep, CAP_W, badge);
    int pid = fork();
    if(pid == 0){
      ipc_close(srv_ep);
      for(int i = 0; i < NITER; i++){
        struct ipc_request_msg req;
        struct ipc_reply_msg resp;
        memset(&req, 0, sizeof(req));
        req.tag = OP_ADD_MUL;
        req.data[0] = i;
        req.data[1] = c * 10;
        ASSERT_EQ(ipc_call(cli_cap, &req, &resp), EIPC_OK, "client ipc_call");
        ASSERT_EQ(resp.status, EIPC_OK, "rpc reply status");
        uint64 expected = (uint64)(i + c * 10) * badge;
        ASSERT_EQ(resp.data[0], expected, "rpc computed value");
        ASSERT_EQ(resp.data[1], badge, "rpc echoed client badge");
      }
      ipc_close(cli_cap);
      exit(0);
    }
    ipc_close(cli_cap);
  }

  for(int c = 0; c < NCLIENTS; c++){
    int st = 0;
    wait(&st);
    ASSERT_EQ(st, 0, "client exit status");
  }

  // Send shutdown RPC to server
  int admin_cap = ipc_cap_mint(srv_ep, CAP_W, 1);
  ipc_close(srv_ep);
  struct ipc_request_msg stop_req;
  struct ipc_reply_msg stop_resp;
  memset(&stop_req, 0, sizeof(stop_req));
  stop_req.tag = OP_STOP;
  ASSERT_EQ(ipc_call(admin_cap, &stop_req, &stop_resp), EIPC_OK, "admin stop call");
  ASSERT_EQ(stop_resp.status, EIPC_OK, "stop reply status");
  ASSERT_EQ(stop_resp.data[0], 0x55AA, "stop reply magic");
  ipc_close(admin_cap);

  int srv_st = 0;
  wait(&srv_st);
  ASSERT_EQ(srv_st, 0, "server exit status");
  printf("OK\n");
}

// 4. Test 3-tier chained microkernel RPC: App -> FS Server -> Disk Driver
static void
test_chained_three_tier_rpc(void)
{
  printf("[4/8] testing 3-tier chained RPC (App -> FS -> Disk)... ");

  int fs_ep = ipc_ep_create();
  int disk_ep = ipc_ep_create();

  int fs_client_cap = ipc_cap_mint(fs_ep, CAP_W, 0x2001);
  int disk_client_cap = ipc_cap_mint(disk_ep, CAP_W, 0x3001);

  // Tier 3: Disk Driver Server
  int disk_pid = fork();
  if(disk_pid == 0){
    ipc_close(fs_ep);
    ipc_close(fs_client_cap);
    ipc_close(disk_client_cap);

    struct ipc_request_msg req;
    struct ipc_reply_msg rep;
    ASSERT_EQ(ipc_recv(disk_ep, &req), EIPC_OK, "disk recv");
    ASSERT_EQ(req.badge, 0x3001, "disk verified FS badge");
    ASSERT_EQ(req.tag, 0xD15C, "disk read opcode");

    memset(&rep, 0, sizeof(rep));
    rep.status = EIPC_OK;
    rep.data[0] = req.data[0] * 4096 + 0xABCD; // Simulated block data
    ASSERT_EQ(ipc_reply(0, &rep), EIPC_INVAL, "zero rcvid rejected");
    ASSERT_EQ(ipc_reply(req.rcvid, 0), EIPC_INVAL, "null reply rejected");
    ASSERT_EQ(ipc_reply(req.rcvid, &rep), EIPC_OK, "disk reply");
    ASSERT_EQ(ipc_reply(req.rcvid, &rep), EIPC_DEAD, "duplicate reply with spent rcvid");
    ipc_close(disk_ep);
    exit(0);
  }

  // Tier 2: FS Server (receives call from App, makes nested ipc_call to Disk, replies to App)
  int fs_pid = fork();
  if(fs_pid == 0){
    ipc_close(fs_client_cap);
    ipc_close(disk_ep);

    struct ipc_request_msg app_req, disk_req;
    struct ipc_reply_msg disk_resp, app_rep;
    ASSERT_EQ(ipc_recv(fs_ep, &app_req), EIPC_OK, "fs recv from app");
    ASSERT_EQ(app_req.badge, 0x2001, "fs verified App badge");

    // While App is still waiting in BLOCKED_REPLY on FS, FS calls Disk Driver!
    memset(&disk_req, 0, sizeof(disk_req));
    disk_req.tag = 0xD15C;
    disk_req.data[0] = app_req.data[0] + 10; // Translate inode -> blockno
    ASSERT_EQ(ipc_call(disk_client_cap, &disk_req, &disk_resp), EIPC_OK, "fs -> disk call");
    ASSERT_EQ(disk_resp.status, EIPC_OK, "disk reply status");

    memset(&app_rep, 0, sizeof(app_rep));
    app_rep.status = EIPC_OK;
    app_rep.data[0] = disk_resp.data[0] + 1;
    ASSERT_EQ(ipc_reply(app_req.rcvid, &app_rep), EIPC_OK, "fs -> app reply");

    ipc_close(disk_client_cap);
    ipc_close(fs_ep);
    exit(0);
  }

  // Tier 1: User Application
  ipc_close(fs_ep);
  ipc_close(disk_ep);
  ipc_close(disk_client_cap);

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  req.tag = 1;
  req.data[0] = 5; // Inode 5 -> block 15 -> 15*4096 + 0xABCD + 1
  ASSERT_EQ(ipc_call(fs_client_cap, &req, &resp), EIPC_OK, "app -> fs call");
  ASSERT_EQ(resp.status, EIPC_OK, "app reply status");
  ASSERT_EQ(resp.data[0], 15 * 4096 + 0xABCD + 1, "end-to-end 3-tier result");
  ipc_close(fs_client_cap);

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "tier child 1");
  wait(&st);
  ASSERT_EQ(st, 0, "tier child 2");
  printf("OK\n");
}

// 5. Test kill() unlink safety & server crash recovery
static void
test_kill_and_crash_recovery(void)
{
  printf("[5/8] testing kill() queue unlink & server crash recovery... ");

  // Part A: Kill a client blocked in BLOCKED_SEND, verify endpoint stays healthy
  int ep = ipc_ep_create();
  int send_cap = ipc_cap_mint(ep, CAP_W, 0x88);

  int victim = fork();
  if(victim == 0){
    ipc_close(ep);
    struct ipc_request_msg m;
    memset(&m, 0, sizeof(m));
    m.tag = 0xBAD;
    ipc_send(send_cap, &m); // Will block in BLOCKED_SEND
    exit(0);
  }

  pause(2); // Let victim enter BLOCKED_SEND on ep->sendq
  ASSERT_EQ(kill(victim), 0, "kill blocked sender");
  int st = 0;
  wait(&st);

  // Now send a valid message from another child and verify queue wasn't corrupted
  int healthy = fork();
  if(healthy == 0){
    ipc_close(ep);
    struct ipc_request_msg m;
    memset(&m, 0, sizeof(m));
    m.tag = 0x600D;
    ASSERT_EQ(ipc_send(send_cap, &m), EIPC_OK, "healthy send after kill");
    ipc_close(send_cap);
    exit(0);
  }
  ipc_close(send_cap);

  struct ipc_request_msg rmsg;
  ASSERT_EQ(ipc_recv(ep, &rmsg), EIPC_OK, "recv after victim killed");
  ASSERT_EQ(rmsg.tag, 0x600D, "received healthy message");
  wait(&st);
  ASSERT_EQ(st, 0, "healthy sender exit");
  ipc_close(ep);

  // Part B: Server crashes mid-RPC while client is in BLOCKED_REPLY
  int crash_ep = ipc_ep_create();
  int crash_cli = ipc_cap_mint(crash_ep, CAP_W, 0x99);

  int crashing_srv = fork();
  if(crashing_srv == 0){
    ipc_close(crash_cli);
    struct ipc_request_msg req;
    ASSERT_EQ(ipc_recv(crash_ep, &req), EIPC_OK, "crashing server recv");
    // Crash immediately WITHOUT replying!
    exit(1);
  }
  ipc_close(crash_ep);

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  req.tag = 123;
  // Client must wake up with EIPC_DEAD instead of hanging forever!
  ASSERT_EQ(ipc_call(crash_cli, &req, &resp), EIPC_DEAD, "client detects dead server");
  ipc_close(crash_cli);
  wait(&st);
  printf("OK\n");
}

// 6. Test asynchronous notifications (coalescing & wakeup)
static void
test_async_notifications(void)
{
  printf("[6/8] testing async notifications (coalescing & wakeup)... ");

  int ep = ipc_ep_create();
  int notify_cap = ipc_cap_mint(ep, CAP_W, 0);

  // Coalesce multiple non-blocking notifications before recv
  ASSERT_EQ(ipc_notify(notify_cap, (1ULL << 0)), EIPC_OK, "notify bit 0");
  ASSERT_EQ(ipc_notify(notify_cap, (1ULL << 3)), EIPC_OK, "notify bit 3");
  ASSERT_EQ(ipc_notify(notify_cap, (1ULL << 7)), EIPC_OK, "notify bit 7");

  struct ipc_request_msg msg;
  ASSERT_EQ(ipc_recv(ep, &msg), EIPC_OK, "recv coalesced notify");
  ASSERT_EQ(msg.tag, IPC_TAG_NOTIFY, "tag is IPC_TAG_NOTIFY");
  ASSERT_EQ(msg.badge, 0, "badge is zero on notify");
  ASSERT_EQ(msg.notify, (1ULL << 0) | (1ULL << 3) | (1ULL << 7), "merged bitmask");

  // Test waking up a sleeping receiver via ipc_notify
  int pid = fork();
  if(pid == 0){
    ipc_close(ep);
    pause(2);
    ASSERT_EQ(ipc_notify(notify_cap, 0xF00DULL), EIPC_OK, "child notify wakeup");
    ipc_close(notify_cap);
    exit(0);
  }
  ipc_close(notify_cap);

  ASSERT_EQ(ipc_recv(ep, &msg), EIPC_OK, "woken by child notify");
  ASSERT_EQ(msg.tag, IPC_TAG_NOTIFY, "wakeup notify tag");
  ASSERT_EQ(msg.badge, 0, "wakeup notify badge is zero");
  ASSERT_EQ(msg.notify, 0xF00DULL, "wakeup notify bits");
  ipc_close(ep);

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "notify child exit");
  printf("OK\n");
}

// 7. Test multi-slot deferred replies (out-of-order, ABA safety, >NIPC_REPLY backpressure)
static void
test_deferred_multi_reply_and_aba(void)
{
  printf("[7/8] testing multi-slot rcvid (out-of-order, ABA & full-table)... ");

  // Part A: Receive 3 concurrent ipc_calls WITHOUT replying, then reply in reverse order
  int ep = ipc_ep_create();
  for(int i = 0; i < 3; i++){
    int ccap = ipc_cap_mint(ep, CAP_W, 0x500 + i);
    if(fork() == 0){
      ipc_close(ep);
      struct ipc_request_msg req;
      struct ipc_reply_msg resp;
      memset(&req, 0, sizeof(req));
      req.tag = 10 + i;
      req.data[0] = 100 + i;
      ASSERT_EQ(ipc_call(ccap, &req, &resp), EIPC_OK, "deferred client call");
      ASSERT_EQ(resp.status, EIPC_OK, "deferred reply status");
      ASSERT_EQ(resp.data[0], (uint64)(100 + i) * 10, "out-of-order reply matched right client");
      ipc_close(ccap);
      exit(0);
    }
    ipc_close(ccap);
  }

  struct ipc_request_msg reqs[3];
  struct ipc_reply_msg rep;
  for(int i = 0; i < 3; i++){
    ASSERT_EQ(ipc_recv(ep, &reqs[i]), EIPC_OK, "recv without replying previous");
  }
  for(int i = 2; i >= 0; i--){
    memset(&rep, 0, sizeof(rep));
    rep.status = EIPC_OK;
    rep.data[0] = reqs[i].data[0] * 10;
    ASSERT_EQ(ipc_reply(reqs[i].rcvid, &rep), EIPC_OK, "reverse-order ipc_reply");
  }
  for(int i = 0; i < 3; i++){
    int st = 0;
    wait(&st);
    ASSERT_EQ(st, 0, "deferred client exit");
  }

  // Part B: ABA generation check when a BLOCKED_REPLY client is killed and slot is reused
  int ccap = ipc_cap_mint(ep, CAP_W, 0x700);
  int victim = fork();
  if(victim == 0){
    ipc_close(ep);
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    memset(&req, 0, sizeof(req));
    req.tag = 1;
    ipc_call(ccap, &req, &resp);
    exit(0);
  }

  struct ipc_request_msg vreq;
  ASSERT_EQ(ipc_recv(ep, &vreq), EIPC_OK, "recv victim call");
  uint64 stale_rcvid = vreq.rcvid;

  // Kill victim while it is in BLOCKED_REPLY (frees slot 0 on server)
  ASSERT_EQ(kill(victim), 0, "kill BLOCKED_REPLY victim");
  wait(0);

  // Spawn replacement client that reuses slot 0 with a higher generation
  int newcomer = fork();
  if(newcomer == 0){
    ipc_close(ep);
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    memset(&req, 0, sizeof(req));
    req.tag = 2;
    req.data[0] = 0xCAFE;
    ASSERT_EQ(ipc_call(ccap, &req, &resp), EIPC_OK, "newcomer ipc_call");
    ASSERT_EQ(resp.status, EIPC_OK, "newcomer reply status");
    ASSERT_EQ(resp.data[0], 0xCAFE + 1, "newcomer got its own reply, not stale reply");
    ipc_close(ccap);
    exit(0);
  }
  ipc_close(ccap);

  struct ipc_request_msg nreq;
  ASSERT_EQ(ipc_recv(ep, &nreq), EIPC_OK, "recv newcomer call");
  // Stale rcvid must fail with EIPC_DEAD and MUST NOT wake newcomer!
  memset(&rep, 0, sizeof(rep));
  rep.status = -99;
  rep.data[0] = 0xBADBAD;
  ASSERT_EQ(ipc_reply(stale_rcvid, &rep), EIPC_DEAD, "stale rcvid rejected by gen check");

  rep.status = EIPC_OK;
  rep.data[0] = nreq.data[0] + 1;
  ASSERT_EQ(ipc_reply(nreq.rcvid, &rep), EIPC_OK, "valid newcomer rcvid reply");
  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "newcomer exit");

  // Part C: > NIPC_REPLY (18 > 16) concurrent callers + async notify while full
  const int NOVER = NIPC_REPLY + 2;
  int srv_pid = fork();
  if(srv_pid == 0){
    uint64 rcvids[NIPC_REPLY];
    uint64 vals[NIPC_REPLY];
    struct ipc_request_msg m;
    struct ipc_reply_msg r;

    // Fill all 16 reply slots without replying!
    for(int i = 0; i < NIPC_REPLY; i++){
      ASSERT_EQ(ipc_recv(ep, &m), EIPC_OK, "fill slot recv");
      rcvids[i] = m.rcvid;
      vals[i] = m.data[0];
    }

    // Even with all 16 reply slots full and 2 extra clients queued in sendq,
    // server must STILL receive async notifications without deadlocking!
    ASSERT_EQ(ipc_recv(ep, &m), EIPC_OK, "recv notify while reply slots full");
    ASSERT_EQ(m.tag, IPC_TAG_NOTIFY, "received notify while full");
    ASSERT_EQ(m.rcvid, 0, "notify rcvid is 0");

    // Flush the 16 pending callers, freeing slots for the 2 queued in sendq
    for(int i = 0; i < NIPC_REPLY; i++){
      memset(&r, 0, sizeof(r));
      r.status = EIPC_OK;
      r.data[0] = vals[i] + 1000;
      ASSERT_EQ(ipc_reply(rcvids[i], &r), EIPC_OK, "flush full slot");
    }

    // Now receive and reply to the remaining 2 queued callers from sendq
    for(int i = 0; i < NOVER - NIPC_REPLY; i++){
      ASSERT_EQ(ipc_recv(ep, &m), EIPC_OK, "recv queued overflow caller");
      memset(&r, 0, sizeof(r));
      r.status = EIPC_OK;
      r.data[0] = m.data[0] + 1000;
      ASSERT_EQ(ipc_reply(m.rcvid, &r), EIPC_OK, "reply queued overflow caller");
    }
    ipc_close(ep);
    exit(0);
  }

  for(int i = 0; i < NOVER; i++){
    int wcap = ipc_cap_mint(ep, CAP_W, 0x800 + i);
    if(fork() == 0){
      ipc_close(ep);
      struct ipc_request_msg req;
      struct ipc_reply_msg resp;
      memset(&req, 0, sizeof(req));
      req.tag = 77;
      req.data[0] = i;
      ASSERT_EQ(ipc_call(wcap, &req, &resp), EIPC_OK, "overflow client call");
      ASSERT_EQ(resp.status, EIPC_OK, "overflow reply status");
      ASSERT_EQ(resp.data[0], (uint64)i + 1000, "overflow client result");
      ipc_close(wcap);
      exit(0);
    }
    ipc_close(wcap);
  }

  // Let all 18 clients issue ipc_call (16 fill slots, 2 queue in sendq), then send notify
  pause(3);
  ASSERT_EQ(ipc_notify(ep, 0x42), EIPC_OK, "trigger flush notify");
  ipc_close(ep);

  for(int i = 0; i < NOVER + 1; i++){
    wait(&st);
    ASSERT_EQ(st, 0, "overflow test child exit");
  }
  printf("OK\n");
}

// 8. Test orthogonal IRQ routing (bind/enable/ack/disable/unbind) & benchmark
static void
test_irq_routing_and_bench(void)
{
  printf("[8/8] testing IRQ bind/enable/ack/disable/unbind & RPC benchmark... ");

  int ep = ipc_ep_create();
  const uint64 TIMER_BIT = (1ULL << 16);
  const uint64 PROBE_BIT = (1ULL << 1);

  // 1. Bind starts disabled: ack before enable is rejected, and no ticks arrive
  ASSERT_EQ(irq_bind(IRQ_TIMER, ep, TIMER_BIT), EIPC_OK, "bind timer IRQ");
  ASSERT_EQ(irq_bind(IRQ_TIMER, ep, TIMER_BIT), EIPC_BUSY, "double bind rejected");
  ASSERT_EQ(irq_ack(IRQ_TIMER, ep), EIPC_INVAL, "ack while disabled rejected");

  pause(2);
  ASSERT_EQ(ipc_notify(ep, PROBE_BIT), EIPC_OK, "probe notify before enable");
  struct ipc_request_msg msg;
  ASSERT_EQ(ipc_recv(ep, &msg), EIPC_OK, "recv probe before enable");
  ASSERT_EQ(msg.badge, 0, "badge zero on probe notify");
  ASSERT_EQ(msg.notify, PROBE_BIT, "no timer IRQ delivered before irq_enable");

  // 2. Enable IRQ and receive + ack 3 real hardware timer interrupts
  ASSERT_EQ(irq_enable(IRQ_TIMER, ep), EIPC_OK, "enable timer IRQ");
  for(int i = 0; i < 3; i++){
    ASSERT_EQ(ipc_recv(ep, &msg), EIPC_OK, "recv timer IRQ notification");
    ASSERT_EQ(msg.tag, IPC_TAG_NOTIFY, "ISR notification tag");
    ASSERT_EQ(msg.badge, 0, "ISR notification badge zero");
    ASSERT_EQ(msg.notify, TIMER_BIT, "ISR notification bit");
    ASSERT_EQ(irq_ack(IRQ_TIMER, ep), EIPC_OK, "ack timer IRQ");
  }

  // 3. Disable IRQ: drain any in-flight tick, then verify no new ticks arrive
  ASSERT_EQ(irq_disable(IRQ_TIMER, ep), EIPC_OK, "disable timer IRQ");
  ASSERT_EQ(ipc_notify(ep, PROBE_BIT), EIPC_OK, "drain notify after disable");
  ASSERT_EQ(ipc_recv(ep, &msg), EIPC_OK, "recv drain after disable");
  pause(2);
  ASSERT_EQ(ipc_notify(ep, PROBE_BIT), EIPC_OK, "probe notify while disabled");
  ASSERT_EQ(ipc_recv(ep, &msg), EIPC_OK, "recv probe while disabled");
  ASSERT_EQ(msg.notify, PROBE_BIT, "no timer IRQ delivered after irq_disable");

  // 4. Invalid cap (-1) and unauthorized endpoint checks
  ASSERT_EQ(irq_bind(IRQ_TIMER, -1, TIMER_BIT), EIPC_INVAL, "bind with -1 rejected");
  int other_ep = ipc_ep_create();
  ASSERT_EQ(irq_enable(IRQ_TIMER, other_ep), EIPC_PERM, "enable with wrong ep rejected");
  ASSERT_EQ(irq_disable(IRQ_TIMER, other_ep), EIPC_PERM, "disable with wrong ep rejected");
  ASSERT_EQ(irq_ack(IRQ_TIMER, other_ep), EIPC_PERM, "ack with wrong ep rejected");
  ASSERT_EQ(irq_unbind(IRQ_TIMER, other_ep), EIPC_PERM, "unbind with wrong ep rejected");
  // Kernel-owned UART0_IRQ (10) cannot be hijacked
  ASSERT_EQ(irq_bind(10, other_ep, 1), EIPC_BUSY, "kernel-owned IRQ protected");
  ipc_close(other_ep);

  // 5. Unbind timer IRQ and test external PLIC IRQ enable + auto-cleanup on close
  ASSERT_EQ(irq_unbind(IRQ_TIMER, ep), EIPC_OK, "unbind timer IRQ");
  ASSERT_EQ(irq_bind(15, ep, (1ULL << 15)), EIPC_OK, "bind PLIC IRQ 15");
  ASSERT_EQ(irq_enable(15, ep), EIPC_OK, "enable PLIC IRQ 15");
  ASSERT_EQ(ipc_close(ep), EIPC_OK, "close ep auto-disables & unbinds IRQ 15");

  // Re-binding IRQ 15 on a fresh endpoint must succeed if auto-unbind worked
  int ep2 = ipc_ep_create();
  ASSERT_EQ(irq_bind(15, ep2, (1ULL << 15)), EIPC_OK, "re-bind PLIC IRQ 15");
  ASSERT_EQ(irq_unbind(15, ep2), EIPC_OK, "unbind PLIC IRQ 15");
  ipc_close(ep2);
  printf("OK\n");

  // Quick round-trip benchmark: 2000 RPCs vs 2000 pipe ping-pongs
  const int BENCH_N = 2000;
  int bench_ep = ipc_ep_create();
  int cli_cap = ipc_cap_mint(bench_ep, CAP_W, 1);
  int srv_pid = fork();
  if(srv_pid == 0){
    ipc_close(cli_cap);
    struct ipc_request_msg req;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    uint64 prev_rcvid = 0;
    for(int i = 0; i < BENCH_N; i++){
      ipc_reply_recv(bench_ep, prev_rcvid, prev_rcvid ? &rep : 0, &req);
      rep.status = EIPC_OK;
      rep.data[0] = req.data[0] + 1;
      prev_rcvid = req.rcvid;
    }
    ipc_reply(prev_rcvid, &rep);
    ipc_close(bench_ep);
    exit(0);
  }
  ipc_close(bench_ep);

  int t0 = uptime();
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  for(int i = 0; i < BENCH_N; i++){
    req.data[0] = i;
    ipc_call(cli_cap, &req, &resp);
  }
  int ipc_ticks = uptime() - t0;
  ipc_close(cli_cap);
  wait(0);

  int p2c[2], c2p[2];
  pipe(p2c);
  pipe(c2p);
  int ppid = fork();
  if(ppid == 0){
    struct ipc_request_msg rbuf;
    struct ipc_reply_msg wbuf;
    memset(&wbuf, 0, sizeof(wbuf));
    for(int i = 0; i < BENCH_N; i++){
      read(p2c[0], &rbuf, sizeof(rbuf));
      write(c2p[1], &wbuf, sizeof(wbuf));
    }
    exit(0);
  }
  int t1 = uptime();
  struct ipc_request_msg wbuf;
  struct ipc_reply_msg rbuf;
  memset(&wbuf, 0, sizeof(wbuf));
  for(int i = 0; i < BENCH_N; i++){
    write(p2c[1], &wbuf, sizeof(wbuf));
    read(c2p[0], &rbuf, sizeof(rbuf));
  }
  int pipe_ticks = uptime() - t1;
  close(p2c[0]); close(p2c[1]); close(c2p[0]); close(c2p[1]);
  wait(0);

  printf("benchmark (%d round-trips, %dB req / %dB resp): ipc_call=%d ticks, pipe=%d ticks\n",
         BENCH_N, (int)sizeof(struct ipc_request_msg), (int)sizeof(struct ipc_reply_msg),
         ipc_ticks, pipe_ticks);
}

int
main(void)
{
  printf("=== xv6 Microkernel IPC Test Suite ===\n");
  test_cap_permissions_and_badge();
  test_sync_send_recv_eof();
  test_concurrent_rpc();
  test_chained_three_tier_rpc();
  test_kill_and_crash_recovery();
  test_async_notifications();
  test_deferred_multi_reply_and_aba();
  test_irq_routing_and_bench();
  printf("=== ALL IPC TESTS PASSED! ===\n");
  exit(0);
}
