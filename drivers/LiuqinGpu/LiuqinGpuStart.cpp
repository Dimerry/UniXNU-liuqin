/* SPDX-License-Identifier: MIT */
#include "GpuUserClient.h"
#include "LiuqinGpuHandOver.h"
#include "LiuqinGpuHang.h"
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <mach/vm_param.h>

/* package/CpuFreqProbe.cpp: both governors hear of the work. */
extern "C" void liuqin_gpu_work(void) __attribute__((weak_import));

namespace {
enum : uint32_t {LooksPerSecond=1000/LiuqinGpuWatchdog::LookMs,DescribeLooks=60*LooksPerSecond};
enum : uint32_t {HangReported=1,HangRing=2};           /* the GPU says it stands still; the ring takes nothing any more */
struct LiuqinGpu {
    LiuqinGpuBoard board;
    LiuqinGpuHandOver over;
    GpuDevice device;
    A830Call *retire;
    uint32_t resumePending;
    uint32_t hang;                                     /* those of the two that happened */
};
LiuqinGpu *gpu;                                        /* once it started */

void log(const char *line) {IOLog("LIUQIN GPU: %s\n",line);}
void retired(void *self,void *) {static_cast<LiuqinGpu *>(self)->device.retired();}
/* Any context. */
void hung(LiuqinGpu *g,uint32_t how)
{
    __atomic_fetch_or(&g->hang,how,__ATOMIC_RELEASE);
    thread_wakeup(event_t(&g->hang));
}
void recover(LiuqinGpu *g,const char *why,bool blame)
{
    if(g->device.lost())return;
    const uint64_t began=a830Now();
    log(why);
    g->board.stuck();
    uint32_t skipped=0,replayed=0;
    const IOReturn status=liuqinGpuRecover(g->board,g->device,blame,&skipped,&replayed);
    IOLog("LIUQIN GPU: recovery 0x%x after %llu us, programs that lost jobs %u, jobs run again %u\n",status,a830AbsToNs(a830Now()-began)/1000,skipped,
          replayed);
    if(status)g->device.lose();
}
/* Buffers and surfaces nothing uses give their pages back; page faults are put down to who made them; and a GPU that gets nowhere starts
 * again without the job it stood in. */
void watch(void *self,wait_result_t)
{
    auto *g=static_cast<LiuqinGpu *>(self);
    thread_set_thread_name(current_thread(),"liuqin-gpu-watch");
    LiuqinGpuWatchdog dog;
    unsigned pairAttempts=0;
    for(unsigned look=1;;++look) {
        assert_wait_timeout(event_t(&g->hang),THREAD_UNINT,LiuqinGpuWatchdog::LookMs,NSEC_PER_MSEC);
        if(__atomic_load_n(&g->hang,__ATOMIC_ACQUIRE))thread_wakeup(event_t(&g->hang));   /* it came before the wait */
        thread_block(THREAD_CONTINUE_NULL);
        uint64_t address=0;
        if(g->board.fault(&address))g->device.faulted(address);
        if(look%LooksPerSecond==0)g->device.tick();
        const uint32_t fence=__atomic_load_n(g->board.fence,__ATOMIC_ACQUIRE);
        const char *stuck=dog.look(fence==g->board.ring->lastSubmitted(),g->board.progress()*31+fence,g->board.busy());
        if(const uint32_t how=__atomic_exchange_n(&g->hang,0,__ATOMIC_ACQ_REL))
            recover(g,how&HangReported?"hang detected by the GPU":"the ring takes nothing any more",how&HangReported);
        else if(stuck)recover(g,stuck,true);
        if(__atomic_exchange_n(&g->resumePending,0u,__ATOMIC_ACQ_REL))pairAttempts=60*LooksPerSecond;
        if(pairAttempts && !g->device.lost()) {
            const IOReturn result=liuqinPairAfterSleep(g->board,g->device);
            --pairAttempts;
            if(result!=kIOReturnBusy || !pairAttempts) {
                IOLog("LIUQIN GPU: wake clock pair result=0x%x\n",result);
                pairAttempts=0;
            }
        }
        if(look%DescribeLooks==0) {
            static char text[8192];
            g->device.describe(text,sizeof text);
            for(char *line=text,*end;*line;line=end) {
                for(end=line;*end && *end!='\n';)++end;
                if(*end)*end++=0;
                log(line);
            }
        }
    }
}
/* What the GPU may hold wired: three quarters of the memory, and all but 2 GiB of it. */
uint64_t budget()
{
    const uint64_t most=max_mem/4*3,rest=max_mem>(UINT64_C(2)<<30)?max_mem-(UINT64_C(2)<<30):0;
    return (most<rest?most:rest)&~((UINT64_C(256)<<20)-1);
}
}

IOReturn LiuqinGpuStart(const LiuqinGpuBoard &board,IOService *accelerator,bool *back)
{
    *back=true;
    if(gpu)return kIOReturnBusy;
    auto *g=new LiuqinGpu{};
    if(!g)return kIOReturnNoMemory;
    g->board=board;
    if(!GpuCpuPagesFit() || !(g->retire=a830CallAllocate(retired,g)))return kIOReturnUnsupported;
    IOReturn status=g->over.prepare(board);
    board.note("GPU shared space filled",unsigned(status),g->over.space().rangeCount(),g->over.space().tableBytes());
    if(status)return status;                           /* what was made stays: nothing says that it is unused */

    GpuInfo info{};
    info.chip_id=board.chip_id;info.flags=GpuInfoCached;
    unsigned passes=0;
    if(PE_parse_boot_argn("gpu-passes",&passes,sizeof passes) && passes)info.flags|=GpuInfoLogsPasses|(passes==2?GpuInfoTriesDrawing:0);
    info.gmem_base=board.gmem_base;info.gmem_bytes=board.gmem_bytes;info.uche_trap_base=board.uche_trap_base;
    info.highest_bank_bit=board.highest_bank_bit;info.ubwc_swizzle=board.ubwc_swizzle;info.ubwc_version=board.ubwc_version;
    info.macrotile_mode=board.macrotile_mode;
    info.max_bo_bytes=GpuMemoryMaxBytes;info.budget_bytes=budget();
    GpuDeviceConfig config{};
    config.ring=board.ring;config.fence=board.fence;config.space=&g->over.space();config.info=info;config.output_bits=board.output_bits;
    /* The GPU stays on for as long as the system runs. */
    config.services.context=g;
    config.services.acquire=[](void *) -> IOReturn {return kIOReturnSuccess;};
    config.services.release=[](void *) {};
    config.services.awake=[](void *) {return true;};
    config.services.placed=[](void *) {if(&liuqin_gpu_work)liuqin_gpu_work();};
    config.services.polled=[](void *) {return false;};
    config.services.ring_failed=[](void *self) {hung(static_cast<LiuqinGpu *>(self),HangRing);};
    config.services.log=log;

    GpuClockPair clocks{};
    if((status=g->over.take(&clocks,back)))return status;
    if(board.rehearsal) {*back=g->over.giveBack();return kIOReturnAborted;}
    *back=false;                                       /* the space has the GPU for good */
    if((status=GpuPublish(&g->device,config,accelerator)))return status;
    g->device.setClock(clocks.gpu,clocks.cpu);
    __atomic_store_n(&gpu,g,__ATOMIC_RELEASE);
    thread_t thread=THREAD_NULL;
    if(kernel_thread_start(watch,g,&thread)!=KERN_SUCCESS)return kIOReturnNoResources;
    thread_deallocate(thread);
    return kIOReturnSuccess;
}
extern "C" void liuqin_gpu_after_sleep(void)
{
    if(auto *g=__atomic_load_n(&gpu,__ATOMIC_ACQUIRE))
        __atomic_store_n(&g->resumePending,1u,__ATOMIC_RELEASE);
}
bool LiuqinGpuStarted() {return __atomic_load_n(&gpu,__ATOMIC_ACQUIRE)!=nullptr;}
/* AGXAccelerator::newUserClient (patches/unixnu/0010-gpu-shared-space-client.patch). */
extern "C" bool liuqin_gpu_started(void) {return LiuqinGpuStarted();}
extern "C" IOReturn liuqin_gpu_new_user_client(IOService *provider,task_t task,void *security,UInt32 type,OSDictionary *properties,IOUserClient **handler)
{
    return GpuNewUserClient(provider,task,security,type,properties,handler);
}
void LiuqinGpuInterrupt(bool fence,bool hang)
{
    LiuqinGpu *g=__atomic_load_n(&gpu,__ATOMIC_ACQUIRE);
    if(hang)hung(g,HangReported);
    if(!fence)return;
    g->device.completed();
    a830CallEnter(g->retire);
}
