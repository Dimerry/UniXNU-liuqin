/* SPDX-License-Identifier: MIT */
/* The bank's change from the bring-up's table to the core's space, and the way back; and a hung GPU's start. */
#include "GpuRig.h"
#include "LiuqinGpuHandOver.h"
#include "LiuqinGpuHang.h"

static Rig *rig;
static bool stuck;
static std::mutex turn;                                /* the CP takes one step at a time, whoever watches it */
static uint32_t latched;                               /* a fault that the bring-up left in the bank */

struct Machine {
    enum : uint64_t {First=UINT64_C(2)<<48|0x812345000,MicrocodeIova=0x100000,PowerUpIova=0x301000,ScratchIova=0x302000,GmemBase=0x1000000,
        GmemBytes=0x200000};
    Rig r{Rig::BringUp{First}};
    GpuMemory microcode,power_up,scratch;
    LiuqinGpuHandOver over;
    LiuqinGpuBoard board{};
    static LiuqinGpuBuffer at(const GpuMemory &memory,uint64_t bytes,uint64_t iova) {return {memory.spans()[0].physical,bytes,iova};}
    Machine()
    {
        rig=&r;stuck=false;latched=0;
        CHECK(!microcode.allocate(5*Page,40,true) && !power_up.allocate(Page,40,true) && !scratch.allocate(Page,40,true));
        LiuqinGpuBuffer fences=r.fences();
        fences.bytes=Granule;                          /* the bring-up's records are 4 KiB each, one after another */
        board.ring=&r.ring;board.smmu=r.smmu();board.context_offset=Rig::ContextOffset;board.input_bits=48;board.output_bits=40;
        board.microcode=at(microcode,0x13000,MicrocodeIova);board.ring_memory=r.ringMemory();board.fences=fences;
        board.power_up=at(power_up,Granule,PowerUpIova);board.scratch=at(scratch,Granule,ScratchIova);
        board.fence=r.fence();
        board.clock_slot=reinterpret_cast<volatile uint64_t *>(static_cast<uint8_t *>(scratch.mapping())+Granule-8);
        board.clock_iova=ScratchIova+uint64_t(Granule)-8;
        board.gmem_base=GmemBase;board.gmem_bytes=GmemBytes;
        board.wait=[](uint32_t fence) {
            const std::lock_guard held(turn);
            while(!stuck && rig->step()) {}
            return int32_t(*rig->fence()-fence)>=0;
        };
        board.fault=[](uint64_t *address) {
            const uint32_t fault=latched?std::exchange(latched,0):rig->faults.empty()?0:0x402;
            if(!rig->faults.empty()) {*address=rig->faults.back();rig->faults.clear();}
            return fault;
        };
        board.cut=[](void *) {++rig->cut_off;return kIOReturnSuccess;};
        board.note=[](const char *,unsigned,uint64_t,uint64_t) {};
    }
};
/* The clocks are asked for with a submission nobody waits for but by its slot: the CP is another processor. */
struct Processor {
    std::atomic<bool> stop{false};
    std::thread thread;
    explicit Processor(Machine &m):thread([this,&m] {
        while(!stop) {
            const std::lock_guard held(turn);
            if(*m.board.clock_slot==0 && m.r.ran.size())m.r.step();
        }
    }) {}
    ~Processor() {stop=true;thread.join();}
};

static void handedOver()
{
    Machine m;
    latched=0x402;                                     /* not a fault of the new space's */
    CHECK(!m.over.prepare(m.board));
    CHECK(m.r.ttbr0==Machine::First);                  /* no register so far */
    GpuClockPair clocks{};
    bool back=true;
    m.r.cp_ahead=777;
    {
        Processor cp(m);
        CHECK(!m.over.take(&clocks,&back));
    }
    CHECK((m.r.ttbr0>>48)==3 && m.r.ttbr0!=Machine::First && back);
    const uint64_t expect=m.r.counter(clocks.cpu);
    CHECK(clocks.gpu && (clocks.gpu>expect?clocks.gpu-expect:expect-clocks.gpu)<20*19200);
    /* What the CP had is where it was, in the pages it was in. */
    const auto same=[&](const LiuqinGpuBuffer &b,bool written) {
        for(uint64_t at=0;at<b.bytes;at+=Granule)CHECK(m.r.reach(b.iova+at,written)==b.physical+at);
    };
    same(m.board.microcode,false);same(m.board.ring_memory,false);same(m.board.fences,true);same(m.board.power_up,true);
    same(m.board.scratch,true);
    /* A command buffer's accesses are unprivileged (descriptor bit 6 lets them in): not to what the CP goes by. */
    for(const LiuqinGpuBuffer &b:{m.board.ring_memory,m.board.fences,m.board.power_up,m.board.scratch})
        CHECK(!(m.r.descriptor(b.iova)&1u<<6));
    CHECK(m.r.descriptor(Machine::MicrocodeIova)&1u<<6);
    CHECK(!m.r.reach(m.board.scratch.iova+Granule) && !m.r.reach(Machine::MicrocodeIova+0x13000));
    /* Zeros at address 0, nothing at the GMEM window, and the test's pages are gone. */
    for(uint64_t at=0;at<0x10000;at+=Granule) {const uint8_t *zero=m.r.cpu(at);CHECK(zero && !zero[0] && !zero[Granule-1]);}
    CHECK(!m.r.reach(0x10000) && !m.r.reach(Machine::GmemBase) && !m.r.reach(GpuPoolStart));
    GpuRange taken;
    CHECK(m.over.space().reserveAt(&taken,Machine::GmemBase,Granule)==kIOReturnBusy);
    CHECK(!m.over.space().reserve(&taken,Page) && taken.iova==GpuPoolStart);
    CHECK(!m.r.cut_off);
    /* A rehearsal ends with the first table, and the CP still runs. */
    CHECK(m.over.giveBack() && m.r.ttbr0==Machine::First);
}

/* A job in the new space faults, but the CP goes on: the bring-up's table again. */
static void takenBack()
{
    Machine m;
    CHECK(!m.over.prepare(m.board));
    m.board.fault=[](uint64_t *address) {
        static int asked;
        *address=0x1234;
        return asked++?0x402u:0u;
    };
    LiuqinGpuHandOver over;
    CHECK(!over.prepare(m.board));
    GpuClockPair clocks{};
    bool back=false;
    {
        Processor cp(m);
        CHECK(over.take(&clocks,&back)==kIOReturnIOError);
    }
    CHECK(back && m.r.ttbr0==Machine::First);
}

/* The CP does not come back from the first job: nothing may be offered on that GPU, on either table. */
static void lost()
{
    Machine m;
    CHECK(!m.over.prepare(m.board));
    stuck=true;
    GpuClockPair clocks{};
    bool back=true;
    CHECK(m.over.take(&clocks,&back)==kIOReturnTimeout && !back);
}

/* A rehearsal resets the GPU and runs its job again; if the reset fails, neither driver may have the GPU. */
static void rehearsed()
{
    static int stops,starts,ran;
    for(const bool fails:{false,true}) {
        Machine m;
        stops=starts=ran=0;
        m.board.rehearsal=true;
        m.board.stop=[]() -> IOReturn {++stops;ran=int(rig->ran.size());return kIOReturnSuccess;};
        m.board.start=[]() -> IOReturn {
            ++starts;
            const std::lock_guard held(turn);
            return rig->ring.restart(rig->ring.lastSubmitted());
        };
        if(fails)m.board.start=[]() -> IOReturn {++starts;return kIOReturnTimeout;};
        CHECK(!m.over.prepare(m.board));
        GpuClockPair clocks{};
        bool back=fails;
        IOReturn status;
        {
            Processor cp(m);
            status=m.over.take(&clocks,&back);
        }
        CHECK(stops==1 && starts==1 && ran==1);
        if(fails)CHECK(status==kIOReturnTimeout && !back);
        else CHECK(!status && back && m.r.ran.size()==2 && m.over.giveBack() && m.r.ttbr0==Machine::First);
    }
}

/* What is no hang: nothing to do, a CP that moves, a shader of some seconds. */
static void watched()
{
    LiuqinGpuWatchdog dog;
    enum : unsigned {Quiet=LiuqinGpuWatchdog::QuietLooks,Endless=LiuqinGpuWatchdog::EndlessLooks};
    for(unsigned i=0;i<4*Endless;++i)CHECK(!dog.look(true,7,i&1));
    for(unsigned i=0;i<4*Endless;++i)CHECK(!dog.look(false,i,false));
    CHECK(!dog.look(false,1,true));
    for(unsigned i=1;i<Endless;++i)CHECK(!dog.look(false,1,true));
    CHECK(dog.look(false,1,true) && !dog.look(false,1,true));      /* once, then it counts anew */
    CHECK(!dog.look(false,2,false));
    for(unsigned i=1;i<Quiet;++i)CHECK(!dog.look(false,2,false));
    CHECK(dog.look(false,2,false));
    /* A pause between two jobs, however often, is none. */
    for(unsigned i=0;i<4*Endless;++i)CHECK(!dog.look(i%Quiet==0,3,false));
}

/* A program hangs the GPU: it loses what it submitted, the others' jobs run, and the counter that began anew is told to everybody. */
static void recovered()
{
    Rig r;
    rig=&r;
    static bool stopped;
    static std::vector<uint32_t> before;
    stopped=false;
    Client bad(r,"bad"),good(r,"good");
    const uint64_t slot=good.bo().iova;
    LiuqinGpuBoard board{};
    board.ring=&r.ring;
    board.clock_iova=slot;board.clock_slot=reinterpret_cast<volatile uint64_t *>(r.cpu(slot,true));
    board.stop=[]() -> IOReturn {
        CHECK(!stopped && rig->onRing());              /* nobody was told of a loss before the GPU stood still */
        stopped=true;before=rig->ran;
        return kIOReturnSuccess;
    };
    board.start=[]() -> IOReturn {
        CHECK(stopped);stopped=false;
        rig->cp_ahead=UINT64_C(19200000);              /* as if the reset had moved the counter */
        const std::lock_guard held(turn);
        return rig->ring.restart(rig->ring.lastSubmitted());
    };
    const auto bq=bad.queue(),gq=good.queue();
    bad.submit(bq.handle,{{bad.ib(2)}});
    good.submit(gq.handle,{{good.ib(1)}});
    bad.submit(bq.handle,{{bad.ib(4)}});
    good.submit(gq.handle,{{good.ib(3)}});
    board.fence=r.fence();
    CHECK(liuqinPairAfterSleep(board,r.device)==kIOReturnBusy);
    r.hang_at=2;
    r.run();
    CHECK(r.ran.empty() && r.onRing());
    uint32_t skipped=0,replayed=0;
    IOReturn status;
    const uint64_t zero=good.page->clock_zero;
    {
        std::atomic<bool> stop{false};
        *board.clock_slot=1;
        std::thread cp([&] {
            while(!stop) {
                const std::lock_guard held(turn);
                if(*board.clock_slot==0)r.step();
            }
        });
        status=liuqinGpuRecover(board,r.device,true,&skipped,&replayed);
        *board.clock_slot=1;
        stop=true;cp.join();
    }
    CHECK(!status && skipped==1 && replayed && before.empty() && !stopped);
    r.run();
    CHECK((r.ran==std::vector<uint32_t>{1,3}));
    CHECK(good.slot(gq.value_slot)==2 && !good.slot(gq.fault_slot) && bad.slot(bq.value_slot)==2 && bad.slot(bq.fault_slot)==2);
    CHECK(good.page->clock_zero!=zero && !good.page->lost);

    const uint64_t previous=good.page->clock_zero;
    r.cp_ahead+=UINT64_C(19200000);
    {
        std::atomic<bool> stop{false};
        *board.clock_slot=1;
        std::thread cp([&] {
            while(!stop) {
                const std::lock_guard held(turn);
                if(*board.clock_slot==0)r.step();
            }
        });
        status=liuqinPairAfterSleep(board,r.device);
        stop=true;
        cp.join();
    }
    CHECK(!status && good.page->clock_zero!=previous && bad.page->clock_zero==good.page->clock_zero);
    r.run();

    /* A GPU that does not stop gets nothing more, and its jobs stay where they are for lose(). */
    good.submit(gq.handle,{{good.ib(2)}});
    r.run();
    board.stop=[]() -> IOReturn {return kIOReturnTimeout;};
    CHECK(liuqinGpuRecover(board,r.device,true,&skipped,&replayed)==kIOReturnTimeout);
    good.submit(gq.handle,{{good.ib(5)}});
    r.run();
    CHECK(r.ran.size()==2 && good.slot(gq.value_slot)==2);
    r.device.lose();
    CHECK(good.page->lost);
}

/* Memory that does not fit is refused before the bank changes. */
static void refused()
{
    Machine m;
    m.board.scratch.iova=m.board.power_up.iova;
    CHECK(m.over.prepare(m.board)==kIOReturnBusy);
    Machine high;
    high.board.scratch.physical=UINT64_C(1)<<40;
    CHECK(high.over.prepare(high.board)==kIOReturnBadArgument);
    CHECK(high.r.ttbr0==Machine::First);
}

int main()
{
    handedOver();takenBack();lost();rehearsed();refused();watched();recovered();
    a830HostShutdown();
    std::printf("gpu hand-over: %s\n",failures?"FAILED":"ok");
    return failures!=0;
}
