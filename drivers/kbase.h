// A clock of our own for fences on Arm's Mali driver (/dev/mali0, "kbase").
// This version speaks to the job-manager (JM) interface used by older Mali GPUs (e.g. Mali-G76 on Bifrost v7,
// kernel driver uAPI 11.x) instead of CSF KCPU queues. Interface: Linux' uapi of mali_kbase (GPL-2.0 WITH Linux-syscall-note).
// How fences work here:
//   kb_fence: submits a pair of soft jobs, SOFT_EVENT_WAIT (waits on one byte in our own mapped page) + SOFT_FENCE_TRIGGER
//   (creates a real kernel sync_file fd immediately and triggers it when its dependency, the event wait, finishes).
//   kb_done(seq): sets the soft-event byte of every slot with slot.seq <= seq via KBASE_IOCTL_SOFT_EVENT_UPDATE.
// The caller holds a lock (link.h's Xl), same as before. No events are emitted on success (EVENT_ONLY_ON_FAILURE).
#pragma once
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <poll.h>

struct Kbase { int fd=-1; volatile uint64_t*at=nullptr; uint8_t queue=0; int step=0; };                // step: how far the start came, for the log (100 = JM soft-event fence path running)
struct KbVersion { uint16_t major,minor; }; struct KbFlags { uint32_t flags; }; union KbAlloc { struct { uint64_t pages,commit,extension,flags; } in; struct { uint64_t flags,va; } out; }; struct KbQueue { uint8_t id,pad[7]; };
struct KbCommand { uint8_t type,pad[7]; uint64_t arg; uint32_t n,flags; }; struct KbEnqueue { uint64_t at; uint32_t n; uint8_t id,pad[3]; }; struct KbWait { uint64_t at,value; uint8_t op,type,pad[6]; }; struct KbFence { int fd,stream; };

namespace kb_jm {
  struct JobSubmit { uint64_t addr; uint32_t nr_atoms; uint32_t stride; };
  struct SoftEv { uint64_t event; uint32_t status,flags; };
  struct Stream { char name[32]; };
  struct SyncInfo { char name[32]; int status; uint32_t flags,n,pad; uint64_t p; };
  struct Atom {                        // base_jd_atom_v2, 56 bytes (this kernel rejects stride 64, takes 56)
    uint64_t jc;                       // 0: GPU VA of the event byte (EVENT_WAIT) or user pointer to struct {int fd,stream;} (FENCE_TRIGGER)
    uint64_t udata[2];                 // 8
    uint64_t extres_list;              // 24
    uint16_t nr_extres;                // 32
    uint8_t jit_id[2];                 // 34
    struct { uint8_t atom_id,dep_type; } dep[2]; // 36
    uint8_t atom_number;               // 40
    uint8_t prio;                      // 41
    uint8_t device_nr;                 // 42
    uint8_t jobslot;                   // 43
    uint32_t core_req;                 // 44
    uint8_t renderpass_id;             // 48
    uint8_t padding[7];                // 49..55 (must be zero)
  };
  static_assert(sizeof(JobSubmit)==16,"JobSubmit size");
  static_assert(sizeof(SoftEv)==16,"SoftEv size");
  static_assert(sizeof(Atom)==56,"Atom size");

  enum {
    NSLOT = 120,                       // atom numbers 1..240 out of 1..255 (never reused while an atom can still be in the kernel)
    SOFT_FENCE_TRIGGER = 0x202,
    SOFT_EVENT_WAIT = 0x205,
    EVENT_ONLY_FAIL = 1u<<12,
    DEP_TYPE_DATA = 1
  };
  const uint32_t IoctlSubmit = 0x40108002u;          // _IOW(0x80,2,KbSubmit)
  const uint32_t IoctlSoftEvUpdate = 0x4010801cu;    // _IOW(0x80,28,SoftEv)
  const unsigned long IoctlSyncInfo = _IOWR('>',4,SyncInfo);

  struct Slot { uint64_t seq; int keep_fd; uint8_t used, fired; };
  struct State {
    int fd=-1;
    uint64_t ev_gpu=0, done=0;
    volatile unsigned char*ev_cpu=nullptr;
    int tl=-1;
    Slot slot[NSLOT];
    bool ready=false;
  };
  static State g[4];                   // up to 4 independent Kbase contexts per library; zero-initialized at load time

  static State* find(int fd,bool create){
    for(int i=0;i<4;i++)if(g[i].ready&&g[i].fd==fd)return &g[i];
    if(!create)return nullptr;
    for(int i=0;i<4;i++)if(!g[i].ready){ memset(&g[i],0,sizeof(State)); for(int s=0;s<NSLOT;s++)g[i].slot[s].keep_fd=-1; return &g[i]; }
    return nullptr;
  }

  static void drain(int fd){
    // Only read from the event fd after poll() reports POLLIN, and read exactly 24 bytes at a time (base_jd_event_v2).
    for(int i=0;i<64;i++){
      pollfd p; memset(&p,0,sizeof p); p.fd=fd; p.events=POLLIN;
      int r=poll(&p,1,0);
      if(r<=0||!(p.revents&POLLIN))break;
      unsigned char ev[24];
      ssize_t n=read(fd,ev,sizeof ev);
      if(n!=(ssize_t)sizeof ev)break;
    }
  }

  static int fence_status(int fd){
    if(fd<0)return 0;
    SyncInfo si; memset(&si,0,sizeof si);
    if(ioctl(fd,IoctlSyncInfo,&si))return 0;
    return si.status;
  }

  static void fire(State&st,int i){
    if(!st.slot[i].used||st.slot[i].fired)return;
    st.slot[i].fired=1;
    SoftEv se; memset(&se,0,sizeof se);
    se.event=st.ev_gpu+(uint64_t)i; se.status=1; se.flags=0;
    ioctl(st.fd,IoctlSoftEvUpdate,&se);
  }

  static void reap(State&st,bool wait_a_little){
    // A slot can be recycled only once its SOFT_EVENT_UPDATE has been dispatched AND the kernel fence has signalled
    // (positive status on normal trigger, non-zero on cancellation/timeout). Both soft jobs finished under jctx.lock.
    bool polled_one=false;
    for(int i=0;i<NSLOT;i++){
      Slot&s=st.slot[i];
      if(!s.used||!s.fired)continue;
      int status=fence_status(s.keep_fd);
      if(status==0&&wait_a_little&&!polled_one&&s.keep_fd>=0){
        pollfd p; memset(&p,0,sizeof p); p.fd=s.keep_fd; p.events=POLLIN;
        poll(&p,1,2); polled_one=true; status=fence_status(s.keep_fd);
      }
      if(status!=0){
        if(s.keep_fd>=0)close(s.keep_fd);
        s.keep_fd=-1; s.seq=0; s.used=0; s.fired=0;
      }
    }
  }

  static int find_free(State&st){
    for(int i=0;i<NSLOT;i++)if(!st.slot[i].used)return i;
    return -1;
  }

  static int new_pair(Kbase&k,State&st,int slot,uint64_t seq){
    Slot&sl=st.slot[slot];
    st.ev_cpu[slot]=0;
    __sync_synchronize();
    struct { int fd,stream; } bf; bf.fd=-1; bf.stream=st.tl;
    Atom a[2]; memset(a,0,sizeof a);
    a[0].jc=st.ev_gpu+(uint64_t)slot;
    a[0].core_req=SOFT_EVENT_WAIT|EVENT_ONLY_FAIL;
    a[0].atom_number=(uint8_t)(2*slot+1);            // 1..239

    a[1].jc=(uint64_t)(uintptr_t)&bf;
    a[1].core_req=SOFT_FENCE_TRIGGER|EVENT_ONLY_FAIL;
    a[1].atom_number=(uint8_t)(2*slot+2);            // 2..240
    a[1].dep[0].atom_id=(uint8_t)(2*slot+1);
    a[1].dep[0].dep_type=DEP_TYPE_DATA;

    JobSubmit js; memset(&js,0,sizeof js);
    js.addr=(uint64_t)(uintptr_t)a; js.nr_atoms=2; js.stride=56;
    int r=ioctl(k.fd,IoctlSubmit,&js);
    drain(k.fd);
    if(r||bf.fd<0){ if(bf.fd>=0)close(bf.fd); return -1; }
    sl.seq=seq; sl.keep_fd=bf.fd; sl.used=1; sl.fired=0;
    if(seq<=st.done)fire(st,slot);
    int out=fcntl(bf.fd,F_DUPFD_CLOEXEC,3);
    if(out<0){ fire(st,slot); return -1; }
    return out;
  }
}

static bool kb_start(Kbase&k){
  int fd=open("/dev/mali0",O_RDWR|O_CLOEXEC); if(fd<0){ k.step=1; return false; }
  auto fail=[&](int s){ int e=errno; close(fd); k.step=s; errno=e; return false; };
  KbVersion v={0,0}; ioctl(fd,_IOWR(0x80,0,KbVersion),&v);             // JM version check (nr 0), best effort
  KbFlags f={0}; if(ioctl(fd,_IOW(0x80,1,KbFlags),&f))return fail(3);
  long page=sysconf(_SC_PAGESIZE); if(page<4096)page=4096;
  if(mmap(nullptr,(size_t)page,PROT_NONE,MAP_SHARED,fd,3*page)==MAP_FAILED)return fail(4);
  KbAlloc a; memset(&a,0,sizeof a);
  a.in.pages=1; a.in.commit=1; a.in.extension=0; a.in.flags=0x140f;    // CPU_RD|CPU_WR|GPU_RD|GPU_WR|COHERENT_SYSTEM|CACHED_CPU
  if(ioctl(fd,_IOWR(0x80,5,KbAlloc),&a))return fail(5);
  void*p=mmap(nullptr,(size_t)page,PROT_READ|PROT_WRITE,MAP_SHARED,fd,(off_t)a.out.va);
  if(p==MAP_FAILED)return fail(6);
  memset(p,0,(size_t)page);
  uint64_t ev_gpu=(a.out.flags&(1ull<<13))?(uint64_t)(uintptr_t)p:a.out.va; // SAME_VA (bit 13): mmap address == GPU VA
  kb_jm::Stream sc; memset(&sc,0,sizeof sc); memcpy(sc.name,"droidmony-jm",12);
  int tl=ioctl(fd,_IOW(0x80,24,kb_jm::Stream),&sc);

  kb_jm::State*st=kb_jm::find(fd,true); if(!st)return fail(8);
  st->fd=fd; st->ev_cpu=(volatile unsigned char*)p; st->ev_gpu=ev_gpu; st->tl=tl; st->done=0; st->ready=true;
  k.at=(volatile uint64_t*)p; k.queue=0; k.fd=fd; k.step=100;
  return true;
}

// a fence that is finished once kb_done was told SEQ or more; several callers for the same SEQ share one fence (independent dup'd fds)
static int kb_fence(Kbase&k,uint64_t seq){
  if(k.fd<0)return -1;
  kb_jm::State*st=kb_jm::find(k.fd,false);
  if(!st||!st->ready)return -1;
  kb_jm::reap(*st,false);
  for(int i=0;i<kb_jm::NSLOT;i++){
    if(st->slot[i].used&&st->slot[i].seq==seq&&st->slot[i].keep_fd>=0){
      int d=fcntl(st->slot[i].keep_fd,F_DUPFD_CLOEXEC,3);
      if(d>=0)return d;
    }
  }
  int slot=kb_jm::find_free(*st);
  if(slot<0){ kb_jm::reap(*st,true); slot=kb_jm::find_free(*st); }
  if(slot<0)return -1;
  return kb_jm::new_pair(k,*st,slot,seq);
}

static void kb_done(Kbase&k,uint64_t seq){
  if(k.fd<0)return;
  kb_jm::State*st=kb_jm::find(k.fd,false);
  if(!st||!st->ready)return;
  if(seq>st->done)st->done=seq;
  uint64_t d=st->done;
  for(int i=0;i<kb_jm::NSLOT;i++)if(st->slot[i].used&&!st->slot[i].fired&&st->slot[i].seq<=d)kb_jm::fire(*st,i);
  kb_jm::drain(k.fd);
  kb_jm::reap(*st,false);
}
