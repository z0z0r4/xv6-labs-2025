#ifndef _KERNEL_IPC_H_
#define _KERNEL_IPC_H_

// Per-process and system-wide IPC limits
#define NOIPC           16          // Max IPC capabilities per process
#define NIPC_EP         64          // Max active IPC endpoints system-wide
#define IPC_MSG_WORDS   4           // Inline payload words (32 bytes)
#define IPC_REPLY_SHIFT 4
#define NIPC_REPLY      (1 << IPC_REPLY_SHIFT) // Max pending callers per server (16)
#define IPC_REPLY_MASK  (NIPC_REPLY - 1)

// IPC error codes
#define EIPC_OK          0
#define EIPC_INVAL      (-1)        // Invalid argument, cap index, or pointer
#define EIPC_DEAD       (-2)        // Peer exited or endpoint closed
#define EIPC_INTR       (-3)        // Interrupted by kill()
#define EIPC_PERM       (-4)        // Insufficient capability rights
#define EIPC_NOSPACE    (-5)        // Out of endpoints or capability slots
#define EIPC_BUSY       (-6)        // Resource already bound or state busy

// Asynchronous notification tag bit (placed in ipc_msg.tag)
#define IPC_TAG_NOTIFY  (1ULL << 63)

// Capability access rights
#define CAP_R           (1U << 0)   // Can receive messages / notifications
#define CAP_W           (1U << 1)   // Can send / call / notify
#define CAP_GRANT       (1U << 2)   // Can mint derived capabilities
#define CAP_ALL         (CAP_R | CAP_W | CAP_GRANT)

// Standard fixed-size IPC request / notification message (ipc_send / ipc_recv / ipc_call req)
struct ipc_request_msg {
  uint64 tag;                       // Opcode / message type (or IPC_TAG_NOTIFY)
  uint64 badge;                     // Kernel-stamped sender badge (0 on notify)
  uint64 notify;                    // Kernel-stamped async notification bitmask (0 on sync msg)
  uint64 rcvid;                     // Kernel-stamped reply ID (>0 on ipc_call, 0 on send/notify)
  uint64 data[IPC_MSG_WORDS];       // Inline message words
};

// Standard fixed-size IPC reply message (ipc_reply / ipc_call resp)
struct ipc_reply_msg {
  int    status;                    // Service reply status (0 on success, <0 on error)
  uint64 data[IPC_MSG_WORDS];       // Inline reply words
};

struct proc;
struct ipc_endpoint;

// Per-process pending reply slot (server side)
struct ipc_reply_slot {
  int used;
  uint64 gen;                       // Monotonic generation counter (prevents rcvid ABA)
  struct proc *caller;              // Client blocked in BLOCKED_REPLY
};

// Per-process capability table entry
struct ipc_cap {
  int used;
  uint32 rights;                    // Bitmask of CAP_R | CAP_W | CAP_GRANT
  uint64 badge;                     // Unforgeable token stamped on outgoing msgs
  struct ipc_endpoint *ep;
};

#endif // _KERNEL_IPC_H_
