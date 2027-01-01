/* SPDX-License-Identifier: MIT */
#include "GpuUserClient.h"
#include <kern/clock.h>
#include "GpuSurfaceCache.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <string.h>
#include <sys/kernel_types.h>
#include "NativeGOPWire.h"
#include "ExternalFrames.h"

extern "C" {
// Successful handoffs in four latency bins, failed, unpaired. No changes to the client ABI.
uint32_t native_liuqin_handoff[6] = {};
void proc_name(int pid,char *,int);
int proc_selfpid(void);
proc_t current_proc(void);
int csproc_get_platform_binary(proc_t);
const char *cs_identity_get(proc_t);
/* The display driver's hand-off of frames (GopFramebuffer, patches/gopframebuffer/0002). Without a task a frame is not mapped anywhere. */
IOReturn native_gop_handoff_call(uint32_t op,task_t,const void *in,size_t in_bytes,void *out,size_t out_bytes);
IOMemoryDescriptor *native_gop_handoff_memory(void);
IOMemoryDescriptor *native_gop_handoff_frame(uint64_t sequence);
void native_gop_handoff_abandon(void);
/* package/CpuFreqProbe.cpp: the calling thread hands the GPU its program's work. */
void liuqin_gpu_client_submitted(void) __attribute__((weak_import));
}
static_assert(uint32_t(GpuFrameBgra)==uint32_t(NGP_BGRX8888) && uint32_t(GpuFrameHalfLinear)==uint32_t(NGP_RGBA16F_LINEAR) &&
    uint32_t(GpuFrameHalfEncoded)==uint32_t(NGP_RGBA16F_ENCODED));
/* IOSurface.kext's exported members, called with the object first. */
OSObject *surfaceLookUp(OSObject *root,uint32_t id,task_t) __asm("__ZN13IOSurfaceRoot13lookupSurfaceEjP4task");
IOReturn surfacePort(OSObject *root,task_t,OSObject *surface,uint32_t *name) __asm("__ZN13IOSurfaceRoot28copyPortNameForSurfaceInTaskEP4taskP9IOSurfacePj");
IOMemoryDescriptor *surfaceMemory(const OSObject *) __asm("__ZNK9IOSurface19getMemoryDescriptorEv");
uint64_t surfaceOffset(const OSObject *) __asm("__ZNK9IOSurface14getAllocOffsetEv");
uint64_t surfaceBytes(const OSObject *) __asm("__ZNK9IOSurface12getAllocSizeEv");

namespace {
GpuDevice *gDevice;
IOService *gSurfaceRoot;

bool callerIsRenderServer()
{
    proc_t process=current_proc();
    const char *id=process && csproc_get_platform_binary(process)?cs_identity_get(process):nullptr;
    return id && !strcmp(id,"com.apple.WindowServer");
}

bool findSurface(void *task,uint32_t id,void **surface,IOMemoryDescriptor **memory,uint64_t *offset,uint64_t *bytes)
{
    OSObject *found=GpuSurfaceLookUp(static_cast<task_t>(task),id);
    if(!found)return false;
    *memory=surfaceMemory(found);*offset=surfaceOffset(found);*bytes=surfaceBytes(found);
    if(!*memory || !*bytes) {found->release();return false;}
    *surface=found;
    return true;
}
IOMemoryMap *mapIn(IOMemoryDescriptor *memory,void *task,bool cached,uint64_t *address)
{
    IOMemoryMap *map=memory->createMappingInTask(static_cast<task_t>(task),0,kIOMapAnywhere|(cached?0:kIOMapWriteCombineCache));
    if(map)*address=map->getAddress();
    return map;
}
void unmap(IOMemoryMap *map) {map->release();}
void pageDone(void *page) {static_cast<IOBufferMemoryDescriptor *>(page)->release();}
}

static OSObject *surfaceRoot()
{
    IOService *root=__atomic_load_n(&gSurfaceRoot,__ATOMIC_ACQUIRE);
    if(root)return root;
    OSDictionary *match=IOService::nameMatching("IOSurfaceRoot");
    root=match?IOService::copyMatchingService(match):nullptr;
    if(match)match->release();
    if(!root || !root->metaCast("IOSurfaceRoot")) {OSSafeReleaseNULL(root);return nullptr;}
    IOService *none=nullptr;
    if(!__atomic_compare_exchange_n(&gSurfaceRoot,&none,root,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {root->release();root=none;}
    return root;
}
OSObject *GpuSurfaceLookUp(task_t task,uint32_t id)
{
    OSObject *root=surfaceRoot();
    return root?surfaceLookUp(root,id,task):nullptr;
}
IOReturn GpuSurfacePort(task_t task,OSObject *surface,uint32_t *name)
{
    OSObject *root=surfaceRoot();
    return root?surfacePort(root,task,surface,name):kIOReturnNotReady;
}

/* An event on its way to another task: what the send right names. */
class GpuEventPort final : public OSObject {
    OSDeclareFinalStructors(GpuEventPort)
public:
    GpuTimeline *timeline=nullptr;                     /* counted */
    /* Takes the caller's reference. */
    static GpuEventPort *with(GpuTimeline *event)
    {
        auto *port=new GpuEventPort;
        if(!port || !port->init()) {event->release();OSSafeReleaseNULL(port);return nullptr;}
        port->timeline=event;
        return port;
    }
    void free() APPLE_KEXT_OVERRIDE {if(timeline)timeline->release();OSObject::free();}
};
OSDefineMetaClassAndFinalStructors(GpuEventPort,OSObject)

/* The compositor's frames, for the log: the first one the GPU showed, and the 1st, 10th, 100th, ... it did not. */
static void countFrame(uint32_t status)
{
    static uint64_t shown,failed;
    if(!status) {
        if(!__atomic_fetch_add(&shown,1,__ATOMIC_RELAXED))IOLog("LIUQIN GPU: first frame on the panel by the GPU\n");
        return;
    }
    const uint64_t count=__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
    uint64_t mark=1;
    while(mark<count)mark*=10;
    if(mark==count)IOLog("LIUQIN GPU: the GPU left %llu frames to the display driver, the last with 0x%x, after %llu it showed\n",count,status,
                         __atomic_load_n(&shown,__ATOMIC_RELAXED));
}

/* The accelerator's property NativeSandboxGrantProcess opens it to sandboxed programs; the other driver has the name their profiles know. */
class LiuqinGpuUserClient final : public IOUserClient {
    OSDeclareFinalStructors(LiuqinGpuUserClient)
    task_t task_=nullptr;
    GpuConnection *connection_=nullptr;
    IOMemoryMap *page_=nullptr;
    uint64_t handoffSequence_=0,handoffStart_=0;
    uint32_t closed_=0,presents_[GpuScreenCount]={};   /* presents_: it asked for a screen's frames, so the display driver counts on it */
    bool render_server_=false;
    IOReturn screen(uint32_t id,GpuScreen *);
    void abandon(uint32_t id);
    IOReturn nextFrame(const GpuFrameWait &,GpuFrame *);
    IOReturn call(uint32_t method,const void *in,uint32_t in_bytes,void *out,uint32_t out_bytes);
public:
    IOReturn mount(task_t);
    void close();
    IOReturn clientClose() APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndFinalStructors(LiuqinGpuUserClient,IOUserClient)

IOReturn LiuqinGpuUserClient::mount(task_t task)
{
    task_=task;
    if(gDevice->lost())return kIOReturnNotResponding;
    auto *page=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,kIODirectionInOut,GpuPageBytes,GpuCpuPageSize);
    if(!page)return kIOReturnNoMemory;
    memset(page->getBytesNoCopy(),0,GpuPageBytes);
    render_server_=callerIsRenderServer();
    char name[32]={};
    proc_name(proc_selfpid(),name,sizeof name);        /* for the log lines */
    connection_=gDevice->open(static_cast<GpuPage *>(page->getBytesNoCopy()),page,proc_selfpid(),name,render_server_);
    if(!connection_) {page->release();return kIOReturnNoMemory;}
    return (page_=page->createMappingInTask(task,0,kIOMapAnywhere|kIOMapReadOnly))?kIOReturnSuccess:kIOReturnNoMemory;
}
void LiuqinGpuUserClient::close()
{
    if(__atomic_exchange_n(&closed_,1,__ATOMIC_ACQ_REL))return;
    if(connection_)gDevice->close(connection_);
    for(uint32_t id=0;id<GpuScreenCount;++id)abandon(id);
}
void LiuqinGpuUserClient::abandon(uint32_t id)
{
    if(!__atomic_exchange_n(&presents_[id],0,__ATOMIC_ACQ_REL))return;
    if(id==GpuScreenPanel)native_gop_handoff_abandon();
    else if(&sheng_ext_frames_abandon)sheng_ext_frames_abandon();
}
static IOMemoryDescriptor *screenMemory(uint32_t id)
{
    if(id==GpuScreenPanel)return native_gop_handoff_memory();
    return &sheng_ext_frames_memory?sheng_ext_frames_memory():nullptr;
}
static IOMemoryDescriptor *frameMemory(uint64_t sequence)
{
    if(!(sequence&kExternalFrame))return native_gop_handoff_frame(sequence);
    return &sheng_ext_frames_surface?sheng_ext_frames_surface(sequence):nullptr;
}
IOReturn LiuqinGpuUserClient::screen(uint32_t id,GpuScreen *out)
{
    if(id==GpuScreenExternal) {
        IOMemoryDescriptor *memory=screenMemory(id);
        if(!memory)return kIOReturnNotReady;
        memory->release();
        *out={};
        return kIOReturnSuccess;
    }
    NGPMode mode{};
    const IOReturn status=native_gop_handoff_call(NGP_METHOD_MODE,TASK_NULL,nullptr,0,&mode,sizeof mode);
    static uint32_t asked;
    if(!__atomic_fetch_add(&asked,1,__ATOMIC_RELAXED))
        IOLog("LIUQIN GPU: %s asks for the panel: 0x%x, %llux%llu, %llu bytes a row, format %u\n",connection_->name,status,mode.width,mode.height,mode.stride,
              mode.format);
    if(status)return status;
    if(mode.format!=NGP_BGRX8888 || mode.width>UINT32_MAX || mode.height>UINT32_MAX || mode.stride>UINT32_MAX)return kIOReturnUnsupported;
    *out={uint32_t(mode.width),uint32_t(mode.height),uint32_t(mode.stride),0};
    return kIOReturnSuccess;
}
IOReturn LiuqinGpuUserClient::nextFrame(const GpuFrameWait &request,GpuFrame *out)
{
    if(__atomic_load_n(&closed_,__ATOMIC_ACQUIRE))return kIOReturnAborted;
    if(request.screen==GpuScreenExternal) {
        if(!&sheng_ext_frames_wait)return kIOReturnNotReady;
        __atomic_store_n(&presents_[GpuScreenExternal],1,__ATOMIC_RELEASE);
        ExternalFrame given{};
        const IOReturn status=sheng_ext_frames_wait(request.milliseconds,&given);
        if(!status)*out={given.sequence,given.width,given.height,given.bytesPerRow,GpuFrameBgra,given.target,given.targetBytesPerRow,0};
        return status;
    }
    __atomic_store_n(&presents_[GpuScreenPanel],1,__ATOMIC_RELEASE);
    const NGPWait wait={request.milliseconds};
    NGPSwap frame{};
    const IOReturn status=native_gop_handoff_call(NGP_METHOD_WAIT_SWAP,TASK_NULL,&wait,sizeof wait,&frame,sizeof frame);
    if(status)return status;
    if(frame.stride<=UINT32_MAX) {
        // NativeGOPPresenter hands out one swap at a time.
        __atomic_store_n(&handoffStart_,mach_absolute_time(),__ATOMIC_RELAXED);
        __atomic_store_n(&handoffSequence_,frame.sequence,__ATOMIC_RELEASE);
        *out={frame.sequence,frame.width,frame.height,uint32_t(frame.stride),frame.format,0,0,0};
        return kIOReturnSuccess;
    }
    const NGPComplete refused={frame.sequence,uint32_t(kIOReturnUnsupported),0};
    native_gop_handoff_call(NGP_METHOD_COMPLETE_SWAP,TASK_NULL,&refused,sizeof refused,nullptr,0);
    return kIOReturnUnsupported;
}
IOReturn LiuqinGpuUserClient::clientClose()
{
    close();
    terminate();
    return kIOReturnSuccess;
}
void LiuqinGpuUserClient::free()
{
    if(connection_)gDevice->forget(connection_);
    OSSafeReleaseNULL(page_);
    IOUserClient::free();
}
IOReturn LiuqinGpuUserClient::externalMethod(uint32_t selector,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *)
{
    if(!a || a->scalarInputCount || a->scalarOutputCount || a->structureInputDescriptor || a->structureOutputDescriptor)
        return kIOReturnBadArgument;
    return call(selector,a->structureInput,a->structureInputSize,a->structureOutput,a->structureOutputSize);
}
IOReturn LiuqinGpuUserClient::call(uint32_t method,const void *in,uint32_t in_bytes,void *out,uint32_t out_bytes)
{
    enum : uint16_t {Arrays=UINT16_MAX};               /* a header and its arrays, which the device measures */
    static const struct {uint16_t in,out;} sizes[GpuMethodCount]={
        {0,sizeof(GpuInfo)},{sizeof(GpuBoCreate),sizeof(GpuBoCreated)},{sizeof(GpuBoState),sizeof(GpuBoState)},{0,sizeof(GpuQueueCreated)},
        {sizeof(GpuEventCreate),sizeof(GpuEventCreated)},{sizeof(GpuHandle),sizeof(GpuPort)},{sizeof(GpuPoint),0},
        {Arrays,sizeof(GpuSubmitted)},{Arrays,0},{sizeof(GpuHandle),0},{sizeof(GpuWindow),sizeof(GpuWindow)},
        {sizeof(GpuWindowImage),sizeof(GpuWindowImage)},{sizeof(GpuNote),0},
        {sizeof(GpuScreenAsk),sizeof(GpuScreen)},{sizeof(GpuFrameWait),sizeof(GpuFrame)},{sizeof(GpuFrameDone),0}};
    if(method>=GpuMethodCount)return kIOReturnUnsupported;
    if(method>=GpuMethodScreen && !render_server_)return kIOReturnNotPrivileged;
    if((sizes[method].in!=Arrays && in_bytes!=sizes[method].in) || out_bytes!=sizes[method].out)return kIOReturnBadArgument;
    const auto request=[in]<class T>(T *v) {memcpy(v,in,sizeof *v);};
    const auto reply=[out](const auto &v) {memcpy(out,&v,sizeof v);return kIOReturnSuccess;};
    IOReturn status;
    switch(method) {
    case GpuMethodInfo: {
        GpuInfo info;
        gDevice->info(connection_,&info);
        info.page=page_->getAddress();
        return reply(info);
    }
    case GpuMethodBoCreate: {
        GpuBoCreate create;
        GpuBoCreated created;
        request(&create);
        status=gDevice->createBo(connection_,task_,create,&created);
        return status?status:reply(created);
    }
    case GpuMethodBoState: {
        GpuBoState state;
        request(&state);
        status=gDevice->setBoState(connection_,state,&state.state);
        return status?status:reply(state);
    }
    case GpuMethodQueueCreate: {
        GpuQueueCreated created;
        status=gDevice->createQueue(connection_,&created);
        return status?status:reply(created);
    }
    case GpuMethodEventCreate: {
        GpuEventCreate create;
        GpuEventCreated created;
        request(&create);
        if(create.zero || (create.port && create.initial))return kIOReturnBadArgument;
        OSObject *named=nullptr;
        if(create.port && copyObjectForPortNameInTask(task_,create.port,&named)!=kIOReturnSuccess)return kIOReturnBadArgument;
        auto *port=OSDynamicCast(GpuEventPort,named);
        status=create.port && !port?kIOReturnBadArgument:gDevice->createEvent(connection_,port?port->timeline:nullptr,create.initial,&created);
        OSSafeReleaseNULL(named);
        return status?status:reply(created);
    }
    case GpuMethodEventExport: {
        GpuHandle event;
        request(&event);
        GpuTimeline *timeline=gDevice->copyEvent(connection_,event.handle);
        if(!timeline)return kIOReturnBadArgument;
        auto *port=GpuEventPort::with(timeline);
        if(!port)return kIOReturnNoMemory;
        GpuPort name{};
        status=copyPortNameForObjectInTask(task_,port,&name.name);
        port->release();
        return status?status:reply(name);
    }
    case GpuMethodEventSignal: {
        GpuPoint point;
        request(&point);
        return gDevice->signal(connection_,point);
    }
    case GpuMethodSubmit: {
        GpuSubmitted submitted;
        status=gDevice->submit(connection_,in,in_bytes,&submitted.value);
        if(!status && !render_server_ && &liuqin_gpu_client_submitted)liuqin_gpu_client_submitted();
        return status?status:reply(submitted);
    }
    case GpuMethodWait: return gDevice->wait(connection_,in,in_bytes);
    case GpuMethodWindow: {
        GpuWindow window;
        request(&window);
        status=GpuFindWindow(task_,&window);
        return status?status:reply(window);
    }
    case GpuMethodWindowImage: {
        GpuWindowImage image;
        request(&image);
        status=GpuSetWindowImage(task_,&image);
        return status?status:reply(image);
    }
    case GpuMethodNote: {
        GpuNote note;
        request(&note);
        return gDevice->note(connection_,note);
    }
    case GpuMethodScreen: {
        GpuScreenAsk ask;
        GpuScreen what;
        request(&ask);
        if(ask.screen>=GpuScreenCount || ask.zero)return kIOReturnBadArgument;
        status=screen(ask.screen,&what);
        return status?status:reply(what);
    }
    case GpuMethodFrameWait: {
        GpuFrameWait wait;
        GpuFrame frame;
        request(&wait);
        if(wait.screen>=GpuScreenCount)return kIOReturnBadArgument;
        status=nextFrame(wait,&frame);
        return status?status:reply(frame);
    }
    case GpuMethodFrameDone: {
        GpuFrameDone done;
        request(&done);
        if(done.screen>=GpuScreenCount)return kIOReturnBadArgument;
        if(!done.sequence) {                           /* the first frame has number 1 */
            if(done.status)return kIOReturnBadArgument;
            abandon(done.screen);
            return kIOReturnSuccess;
        }
        if(done.screen==GpuScreenExternal)return &sheng_ext_frames_done?sheng_ext_frames_done(done.sequence,IOReturn(done.status)):kIOReturnNotFound;
        const uint64_t end=mach_absolute_time();
        uint64_t expected=done.sequence;
        unsigned bin=5;
        if(__atomic_compare_exchange_n(&handoffSequence_,&expected,0,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)) {
            const uint64_t start=__atomic_load_n(&handoffStart_,__ATOMIC_RELAXED);
            if(end>=start) {
                uint64_t ns=0;
                absolutetime_to_nanoseconds(end-start,&ns);
                bin=done.status?4:ns<=4166666?0:ns<=8333333?1:ns<=16666666?2:3;
            }
        }
        __atomic_fetch_add(&native_liuqin_handoff[bin],1u,__ATOMIC_RELAXED);
        countFrame(done.status);
        const NGPComplete complete={done.sequence,done.status,0};
        return native_gop_handoff_call(NGP_METHOD_COMPLETE_SWAP,TASK_NULL,&complete,sizeof complete,nullptr,0);
    }
    default: {
        GpuHandle object;
        request(&object);
        return gDevice->closeHandle(connection_,object.handle);
    }
    }
}

IOReturn GpuNewUserClient(IOService *provider,task_t task,void *security,uint32_t type,OSDictionary *properties,IOUserClient **handler)
{
    *handler=nullptr;
    if(!gDevice)return kIOReturnNotReady;
    if(type==GpuWindowOpenType)return GpuNewWindowClient(provider,task,security,properties,handler);
    if(type!=GpuOpenType)return kIOReturnUnsupported;
    auto *client=new LiuqinGpuUserClient;
    if(!client)return kIOReturnNoMemory;
    IOReturn status=client->initWithTask(task,security,type,properties)?client->mount(task):kIOReturnNoResources;
    if(!status && !client->attach(provider))status=kIOReturnNoResources;
    if(!status && !client->start(provider)) {client->detach(provider);status=kIOReturnNoResources;}
    if(status) {
        IOLog("LIUQIN GPU: no connection for pid %d: 0x%x\n",proc_selfpid(),status);
        client->close();
        client->release();
        return status;
    }
    *handler=client;
    return kIOReturnSuccess;
}

IOReturn GpuPublish(GpuDevice *device,GpuDeviceConfig config,IOService *accelerator)
{
    if(!GpuWindowsStart())return kIOReturnNoMemory;
    GpuSurfaceCachesStart(device,accelerator,&config.services);
    config.services.surface=findSurface;
    config.services.screen=screenMemory;config.services.frame=frameMemory;
    config.services.map=mapIn;config.services.unmap=unmap;config.services.page_done=pageDone;
    const IOReturn status=device->start(config);
    if(!status)__atomic_store_n(&gDevice,device,__ATOMIC_RELEASE);
    return status;
}
GpuDevice *GpuPublished() {return __atomic_load_n(&gDevice,__ATOMIC_ACQUIRE);}
