/* SPDX-License-Identifier: MIT */
#ifndef LIUQIN_GPU_HANG_H
#define LIUQIN_GPU_HANG_H
#include "GpuClock.h"
#include "GpuDevice.h"
#include "LiuqinGpuBoard.h"

/* When the GPU counts as hung although it does not say so (the source's A830Recovery::watchdogTick). One look() every LookMs. */
class LiuqinGpuWatchdog final {
public:
    enum : unsigned {LookMs=250,QuietLooks=2,EndlessLooks=10000/LookMs};
    /* idle: nothing is unfinished. progress: what board.progress() says, and the fence. busy: something behind the CP works, so a long
     * shader may be running; an endless one is not told from it before EndlessLooks. The reason, null while all is well. */
    const char *look(bool idle,uint64_t progress,bool busy)
    {
        const bool on=idle || progress!=before_;
        before_=progress;
        still_=on?0:still_+1;
        quiet_=on || busy?0:quiet_+1;
        const char *why=quiet_>=QuietLooks?"a job stopped halfway":still_>=EndlessLooks?"a job got nowhere for 10 s":nullptr;
        if(why)still_=quiet_=0;
        return why;
    }
private:
    uint64_t before_=0;
    unsigned still_=0,quiet_=0;
};

// Run only on the recovery thread. Exclude concurrent scheduler placement before
// checking the fence. Never stop or rewind the GPU for a calibration failure.
inline IOReturn liuqinPairAfterSleep(const LiuqinGpuBoard &board,GpuDevice &device)
{
    if(device.lost())return kIOReturnNotReady;
    // Don't stall producers to poll a busy ring. Recheck after stopping submissions.
    if(__atomic_load_n(board.fence,__ATOMIC_ACQUIRE)!=board.ring->lastSubmitted())return kIOReturnBusy;
    device.halt(true);
    IOReturn status=kIOReturnBusy;
    if(__atomic_load_n(board.fence,__ATOMIC_ACQUIRE)==board.ring->lastSubmitted()) {
        GpuClockPair pair{};
        status=gpuPairClocks(*board.ring,board.clock_slot,board.clock_iova,a830NsToAbs(2000000),a830Now,&pair);
        if(!status)device.setClock(pair.gpu,pair.cpu);
    }
    device.halt(false);
    device.retired();
    return status;
}

/* From a hang to a GPU that runs the jobs of everybody who did not cause it. blame: the job it stood in can be the cause; its program loses
 * what it submitted. After a failure the GPU is gone, and the caller says so to the programs. */
inline IOReturn liuqinGpuRecover(const LiuqinGpuBoard &board,GpuDevice &device,bool blame,uint32_t *skipped,uint32_t *replayed)
{
    device.halt(true);
    IOReturn status=board.stop();
    if(status)return status;
    *skipped=device.rewind(blame,replayed);            /* no fence moves any more */
    GpuClockPair clocks{};
    if((status=board.start()) ||
       (status=gpuPairClocks(*board.ring,board.clock_slot,board.clock_iova,a830NsToAbs(10000000),a830Now,&clocks)))return status;
    device.setClock(clocks.gpu,clocks.cpu);
    device.halt(false);
    device.retired();
    return kIOReturnSuccess;
}
#endif
