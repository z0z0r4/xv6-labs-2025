#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "irq.h"
#include "defs.h"

//
// User-space interrupt routing subsystem.
//
// Orthogonal API & responsibilities:
//   - irq_bind / irq_unbind : Manage routing (irq -> endpoint + bit) only;
//                             irq_bind starts disabled and never touches PLIC.
//   - irq_enable / irq_disable : Explicitly enable or disable the interrupt
//                                line at the controller (plic_enable_irq /
//                                plic_disable_irq) while keeping the route.
//   - irq_ack : Pure EOI / completion for a delivered interrupt instance
//               (clears pending_ack state and calls plic_complete_on_hart).
//
// Lock ordering:
//   irq_lock -> ep->lock (inside ipc_ep_*) / plic_lock (inside plic_*)
//

struct irq_route {
  int active;                       // 1 when bound to an endpoint
  int irq_enabled;                  // 1 when enabled via irq_enable()
  int pending_ack;                  // 1 while awaiting user irq_ack()
  int claimed_hart;                 // Hart ID that executed plic_claim(), or -1
  uint64 bit;                       // Notification bit to OR into endpoint
  struct ipc_endpoint *ep;
  uint64 ep_gen;                    // Endpoint generation (prevents ABA on auto-unbind)
};

static struct spinlock irq_lock;
static struct irq_route irq_routes[NIRQ];

void
irqinit(void)
{
  initlock(&irq_lock, "irq_route");
  for(int i = 0; i < NIRQ; i++){
    irq_routes[i].active = 0;
    irq_routes[i].irq_enabled = 0;
    irq_routes[i].pending_ack = 0;
    irq_routes[i].claimed_hart = -1;
    irq_routes[i].bit = 0;
    irq_routes[i].ep = 0;
    irq_routes[i].ep_gen = 0;
  }
}

// Disable hardware delivery on a bound route (completing any claimed PLIC IRQ
// first while PLIC_SENABLE is still set, as required by the RISC-V PLIC spec).
// Caller must hold irq_lock.
static void
irq_disable_locked(int irq)
{
  if(irq > 0){
    if(irq_routes[irq].pending_ack && irq_routes[irq].claimed_hart >= 0)
      plic_complete_on_hart(irq_routes[irq].claimed_hart, irq);
    if(irq_routes[irq].irq_enabled)
      plic_disable_irq(irq);
  }
  irq_routes[irq].irq_enabled = 0;
  irq_routes[irq].pending_ack = 0;
  irq_routes[irq].claimed_hart = -1;
}

// Tear down a bound route completely (disable hardware + detach endpoint).
// Caller must hold irq_lock.
static void
irq_teardown_locked(int irq)
{
  struct ipc_endpoint *ep = irq_routes[irq].ep;

  irq_disable_locked(irq);

  irq_routes[irq].active = 0;
  irq_routes[irq].bit = 0;
  irq_routes[irq].ep = 0;
  irq_routes[irq].ep_gen = 0;

  if(ep)
    ipc_ep_detach_source(ep);
}

// Validate irq range, caller CAP_R on cap, and route ownership under irq_lock.
// On EIPC_OK, returns with irq_lock HELD!
static int
irq_lookup_owned_locked(int irq, int cap)
{
  if(irq < 0 || irq >= NIRQ)
    return EIPC_INVAL;

  struct ipc_endpoint *ep = 0;
  uint64 ep_gen = 0;
  int rc = ipc_cap_resolve(myproc(), cap, CAP_R, &ep, &ep_gen);
  if(rc < 0)
    return rc;

  acquire(&irq_lock);
  if(!irq_routes[irq].active){
    release(&irq_lock);
    return EIPC_INVAL;
  }
  if(irq_routes[irq].ep != ep || irq_routes[irq].ep_gen != ep_gen){
    release(&irq_lock);
    return EIPC_PERM;
  }
  return EIPC_OK;
}

// Called when an IPC endpoint loses its last CAP_R receiver.
void
irq_unbind_ep(struct ipc_endpoint *ep, uint64 ep_gen)
{
  acquire(&irq_lock);
  for(int irq = 0; irq < NIRQ; irq++){
    if(irq_routes[irq].active &&
       irq_routes[irq].ep == ep &&
       irq_routes[irq].ep_gen == ep_gen){
      irq_teardown_locked(irq);
    }
  }
  release(&irq_lock);
}

// Called from trap.c (clockintr / devintr) in interrupt context.
// Returns 1 if the IRQ is owned by a user-space route, 0 otherwise.
int
irq_dispatch(int irq)
{
  if(irq < 0 || irq >= NIRQ)
    return 0;

  acquire(&irq_lock);
  if(!irq_routes[irq].active || irq_routes[irq].ep == 0){
    release(&irq_lock);
    return 0;
  }

  if(irq == IRQ_TIMER){
    if(!irq_routes[irq].irq_enabled || irq_routes[irq].pending_ack){
      release(&irq_lock);
      return 1;
    }
    irq_routes[irq].pending_ack = 1;
    irq_routes[irq].claimed_hart = -1;
    ipc_ep_notify(irq_routes[irq].ep, irq_routes[irq].bit);
    release(&irq_lock);
    return 1;
  }

  // External PLIC IRQ: devintr() has already executed plic_claim() on cpuid().
  if(!irq_routes[irq].irq_enabled){
    // Spurious delivery while disabled: complete immediately and do not notify.
    plic_complete_on_hart(cpuid(), irq);
    release(&irq_lock);
    return 1;
  }

  irq_routes[irq].pending_ack = 1;
  irq_routes[irq].claimed_hart = cpuid();
  ipc_ep_notify(irq_routes[irq].ep, irq_routes[irq].bit);
  release(&irq_lock);
  return 1;
}

uint64
sys_irq_bind(void)
{
  int irq, cap;
  uint64 bit;
  argint(0, &irq);
  argint(1, &cap);
  argaddr(2, &bit);

  if(irq < 0 || irq >= NIRQ || bit == 0)
    return EIPC_INVAL;

  // Guard IRQs currently owned by in-kernel xv6 drivers.
  if(irq == UART0_IRQ || irq == VIRTIO0_IRQ)
    return EIPC_BUSY;

  struct ipc_endpoint *ep = 0;
  uint64 ep_gen = 0;
  int rc = ipc_cap_resolve(myproc(), cap, CAP_R, &ep, &ep_gen);
  if(rc < 0)
    return rc;

  acquire(&irq_lock);
  if(irq_routes[irq].active){
    release(&irq_lock);
    return EIPC_BUSY;
  }

  rc = ipc_ep_attach_source(ep, ep_gen);
  if(rc < 0){
    release(&irq_lock);
    return rc;
  }

  // Pure routing registration: starts disabled and does not touch PLIC.
  irq_routes[irq].active = 1;
  irq_routes[irq].irq_enabled = 0;
  irq_routes[irq].pending_ack = 0;
  irq_routes[irq].claimed_hart = -1;
  irq_routes[irq].bit = bit;
  irq_routes[irq].ep = ep;
  irq_routes[irq].ep_gen = ep_gen;

  release(&irq_lock);
  return EIPC_OK;
}

uint64
sys_irq_unbind(void)
{
  int irq, cap;
  argint(0, &irq);
  argint(1, &cap);

  int rc = irq_lookup_owned_locked(irq, cap);
  if(rc < 0)
    return rc;

  irq_teardown_locked(irq);
  release(&irq_lock);
  return EIPC_OK;
}

uint64
sys_irq_enable(void)
{
  int irq, cap;
  argint(0, &irq);
  argint(1, &cap);

  int rc = irq_lookup_owned_locked(irq, cap);
  if(rc < 0)
    return rc;

  if(!irq_routes[irq].irq_enabled){
    irq_routes[irq].irq_enabled = 1;
    irq_routes[irq].pending_ack = 0;
    irq_routes[irq].claimed_hart = -1;
    if(irq > 0)
      plic_enable_irq(irq);
  }

  release(&irq_lock);
  return EIPC_OK;
}

uint64
sys_irq_disable(void)
{
  int irq, cap;
  argint(0, &irq);
  argint(1, &cap);

  int rc = irq_lookup_owned_locked(irq, cap);
  if(rc < 0)
    return rc;

  if(irq_routes[irq].irq_enabled)
    irq_disable_locked(irq);

  release(&irq_lock);
  return EIPC_OK;
}

uint64
sys_irq_ack(void)
{
  int irq, cap;
  argint(0, &irq);
  argint(1, &cap);

  int rc = irq_lookup_owned_locked(irq, cap);
  if(rc < 0)
    return rc;

  if(!irq_routes[irq].irq_enabled){
    release(&irq_lock);
    return EIPC_INVAL;
  }

  if(irq_routes[irq].pending_ack){
    if(irq > 0 && irq_routes[irq].claimed_hart >= 0)
      plic_complete_on_hart(irq_routes[irq].claimed_hart, irq);
    irq_routes[irq].pending_ack = 0;
    irq_routes[irq].claimed_hart = -1;
  }

  release(&irq_lock);
  return EIPC_OK;
}
