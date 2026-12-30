// SPDX-License-Identifier: BSD-2-Clause-Patent
// One ADSP client services the speaker, the microphones and the external display and dispatches their graph and data replies.
// Portable AudioReach encoders, sequencing and completion tracking are from Sm8750Audio.
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <kern/thread.h>
#include <LogLine.h>
#include "Hardware.h"
#include "HardwareJobs.h"
#include "AudioRecovery.h"
#include "Sm8750AudioState.h"
#include "AudioPcm.h"
#include "CapturePipeline.h"
#include "Playback.h"
#include "OutputVolume.h"
#include "SpeakerRoute.h"
#include "../../common/privilege/CallerPrivilege.h"
#include "AudioSequence.h"
#include "Sm8750Gpr.h"
#include "Sm8750AdspContract.h"
#include "Sm8750DpClient.h"
#include "Sm8750PowerContract.h"
#include "Fs19xx.h"
namespace {
using namespace piano;
constexpr unsigned queueSize=40, spfPauseMs=500;
constexpr const char *speakerRotationKey="piano-speaker-rotation";
static_assert(slots*periodBytes<=pcmDirectionBytes,"periods must fit their actual mapping");
IOService *service;
IOLock *lock;
AudioLifecycleController lifecycle;
uint8_t workerExitWait;
Sm8750AdspChannel *channel;
struct Message { uint8_t bytes[GPR_MAX_PACKET]; unsigned size; uint64_t rxTime; };
RxRing<Message,queueSize> rx;
uint64_t rxOversize;
DspLink link;
unsigned volume=100;
uint32_t speakerDegrees;
bool wakeup, mute, available, inputAvailable, servicePublished;
// Runtime Dolby DAP & FourSemi battery telemetry updates (single worker owner).
int32_t dapTargetQ4=0, dapAppliedQ4=0;
uint32_t dapAppliedEnable=1;
bool dapDirty=false, dapRetry=false;
bool rtPending=false, rtIsDap=false;
uint32_t rtToken=0x30000000u, rtSerial=0, rtBatUv=0;
int32_t rtDapQ4=0;
uint32_t rtDapEnable=1;
uint64_t rtDeadline=0, nextBatCheckMs=0;
uint32_t lastBatUv=0;
bool publishedProt=false, publishedDap=false;
Message workerRxMsg;
uint8_t workerRtPkt[GPR_MAX_PACKET];
// This predicate is shared with a free worker function, not IOService's PM state.
bool gChannelRegistrationComplete;
GprSpfProbe probe;
uint64_t probeDeadline, probeSentAt;
DspSession dsp;

IOLock *loadLock() {
    return __atomic_load_n(&lock, __ATOMIC_ACQUIRE);
}
IOLock *acquireLock() {
    IOLock *current = loadLock();
    if (current) return current;
    IOLock *fresh = IOLockAlloc();
    if (!fresh) return nullptr;
    IOLock *expected = nullptr;
    if (__atomic_compare_exchange_n(&lock, &expected, fresh, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return fresh;
    }
    IOLockFree(fresh);
    return expected;
}
void wakeLocked(IOLock *l) {
    wakeup=true;
    IOLockWakeup(l,&wakeup,true);
}
void wake() {
    IOLock *l=loadLock();
    if(l) wakeLocked(l);
}
// Caller holds l. Clears readiness and state back to Stopped once no worker is active.
IOService *finalizeStoppedLocked() {
    if(lifecycle.workerStarted() && !lifecycle.workerExited()) return nullptr;
    available=false;
    inputAvailable=false;
    channel=nullptr;
    gChannelRegistrationComplete=false;
    IOService *toRelease=lifecycle.takeRetained()?service:nullptr;
    service=nullptr;
    lifecycle.finishStop();
    return toRelease;
}
// Default 2000 ms matches waitForWorkerExitLocked() in drivers/soc/power/PianoPower.cpp (quiesceMca(true) budget in McaWorker.inc).
bool waitForWorkerExitLocked(IOLock *l, unsigned timeoutMs = 2000) {
    uint64_t deadline;
    clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
    while(!lifecycle.workerExited() && lifecycle.state()==AudioLifecycle::Stopping) {
        if(IOLockSleepDeadline(l,&workerExitWait,deadline,THREAD_UNINT)==THREAD_TIMED_OUT)
            return lifecycle.workerExited();
    }
    return lifecycle.workerExited();
}
void linkState(void *,int state) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    if(!lifecycle.acceptsCallbacks()) { IOLockUnlock(l); return; }
    const bool changed=link.state(state);
    wakeLocked(l); IOLockUnlock(l);
    if(changed) IOLog("PianoAudio: adsp_apps link callback up=%d\n",state);
}
void receive(void *,const uint8_t *data,uint32_t size) {
    const uint64_t rxTime=mach_absolute_time();
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    if(!lifecycle.acceptsCallbacks()) { IOLockUnlock(l); return; }
    Message *m=size>GPR_MAX_PACKET?nullptr:rx.reserve();
    if(size>GPR_MAX_PACKET) ++rxOversize;
    if(m) { m->size=size; m->rxTime=rxTime; memcpy(m->bytes,data,size); rx.commit(); }
    wakeLocked(l); IOLockUnlock(l);
}
void control(void *,int level,int muted) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    if(!lifecycle.acceptsRequests()) { IOLockUnlock(l); return; }
    if(level>=0) volume=level>100?100:level;
    if(muted>=0) mute=muted;
    const uint32_t gainQ15=mute?0u:uint32_t(piano_output_volume_q15(int(volume)));
    dapTargetQ4=ar_dap_level_q4_from_percent(int(volume),mute);
    dapDirty=true;
    wakeLocked(l);
    IOService *svc=service;
    if(svc) svc->retain();
    IOLockUnlock(l);
    if(svc) {
        svc->setProperty("PlaybackGainQ15",gainQ15,32);
        svc->setProperty("DolbyDapLevelQ4",uint64_t(int64_t(dapTargetQ4)),64);
        svc->release();
    }
}
unsigned capture(void *,int16_t *stereo,unsigned count) {
    IOLock *l=loadLock();
    if(!l) return 0;
    IOLockLock(l);
    unsigned n=(lifecycle.acceptsRequests() && inputAvailable) ? pianocapture::popLocked(stereo,count) : 0;
    IOLockUnlock(l);
    return n;
}
void inputControl(void *,int level,int muted) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    if(lifecycle.acceptsRequests()) pianocapture::controlLocked(level,muted);
    IOLockUnlock(l);
}

void publishReady(IOService *svc,bool out,bool input) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    if(!lifecycle.acceptsRequests()) { out=false; input=false; }
    bool outChanged=available!=out, inputChanged=inputAvailable!=input;
    available=out; inputAvailable=input;
    IOLockUnlock(l);
    if(!outChanged && !inputChanged) return;
    if(outChanged) svc->setProperty("PlaybackTransportReady",out?kOSBooleanTrue:kOSBooleanFalse);
    if(inputChanged) svc->setProperty("CaptureTransportReady",input?kOSBooleanTrue:kOSBooleanFalse);
    if(!servicePublished && (out || input)) { servicePublished=true; svc->registerService(); }
    svc->messageClients(kIOMessageServicePropertyChange);
}

struct Env {
    static constexpr uint32_t kIova=pcmIova;
    static constexpr unsigned kWindow=pcmDirectionBytes;
    static void lock() { IOLockLock(loadLock()); }
    static void unlock() { IOLockUnlock(loadLock()); }
    static void sleep(void *event) { IOLockSleep(loadLock(),event,THREAD_UNINT); }
    static void wakeup(void *event) { IOLockWakeup(loadLock(),event,false); }
    static int send(const uint8_t *bytes,unsigned size) { return sm8750_adsp_send(channel,bytes,size); }
    static void property(const char *name,uint32_t value) { service->setProperty(name,value,32); }
    static void property(const char *name,uint64_t value) { service->setProperty(name,value,64); }
    static void property(const char *name,bool value) { service->setProperty(name,value?kOSBooleanTrue:kOSBooleanFalse); }
    template<class... A> static void log(const char *format,A... a) { piano_log::logf("PianoAudio: ",format,a...); }
    static void irqs(uint64_t (&counters)[3]) { piano_adsp_irq_counters(&counters[0],&counters[1],&counters[2]); }
    static uint64_t nowUs() { return nowNs()/1000; }
    static void *at(unsigned offset) { return pcmAt(offset); }
    static void clean(void *address,unsigned bytes) { dmaClean(address,bytes); }
};

struct Speaker;
int ampsOnJob(void *context);
int ampsOffJob(void *context) { return runHardwareAction(ampsOff,context); }
struct Speaker {
    static constexpr const char *kName="speaker", *kTag="", *kProperties="Playback";
    static constexpr uint32_t kTokens=0, kPort=AR_PORT_DATA;
    static constexpr unsigned kOffset=0;
    Amplifiers amps;
    ArPlaybackPlan *activePlan=nullptr;
    bool clockHeld=false, acquiring=false, releasing=false;   // the TDM's clock at PRM
    bool useProt=false, useDap=false;

    bool usable() const { return true; }
    bool probe() {
        if(amps.probeAtOpen()) {
            amps.probed(ampsProbe());
            service->setProperty("PlaybackAmplifiers",amps.ready?"ready":"probe failed; probed again at the next open");
        }
        return amps.ready;
    }
    bool prepare() {
        if(!preparePlaybackHardware()) {
            IOLog("PianoAudio: playback hardware preparation failed\n");
            service->setProperty("PlaybackStartupPhase","hardware preparation failed; tried again at the next open");
            return false;
        }
        return probe();
    }
    void release() { releasePlaybackHardware(); }
    void plan(ArPlaybackPlan &p) {
        ar_speaker_defaults(&p);
        IOLock *l=loadLock();
        IOLockLock(l);
        const int32_t levelQ4=ar_dap_level_q4_from_percent(int(volume),mute);
        dapAppliedQ4=levelQ4;
        dapAppliedEnable=levelQ4>AR_DAP_BYPASS_LEVEL?1u:0u;
        dapTargetQ4=levelQ4;
        dapDirty=false;
        dapRetry=false;
        IOLockUnlock(l);
        applySpeakerTuning(p,levelQ4);
        useProt=p.fsm_rx_cfg!=nullptr && p.fsm_tx_cfg!=nullptr && p.battery_uv!=0;
        useDap=p.dap_cfg!=nullptr;
        if(useProt) p.tdm.sync_mode=0;  // Project-SunUEFI / ACDB: short sync (0) for FourSemi TDM RX+TX
        lastBatUv=p.battery_uv;
        nextBatCheckMs=0;
        activePlan=&p;
        p.owner=this; p.sink_on=ampsOnJob; p.sink_off=ampsOffJob;
    }
    const ArStep *steps(bool cleanup,unsigned *count) {
        if(cleanup) return ar_speaker_tuned_steps(useProt?1:0,useDap?1:0,0,0,count);
        const bool hold=!sm8750power::llccIslandReady();
        acquiring=!clockHeld && hold;
        releasing=clockHeld && !hold;
        return ar_speaker_tuned_steps(useProt?1:0,useDap?1:0,clockHeld?1:0,hold?1:0,count);
    }
    void closed(const ArSeq &seq,bool uncertain) {
        if(useProt || useDap) {
            IOLog("PianoAudio: tuning state at close: useProt=%d protVerified=%d useDap=%d dapReady=%d bsg=%ums/%uuV bat=%uuV\n",
                  useProt,activePlan?activePlan->prot_verified:0,useDap,activePlan?activePlan->dap_ready:0,
                  activePlan?activePlan->bsg_interval_ms:0,activePlan?activePlan->bsg_voltage_step_uv:0,
                  activePlan?activePlan->battery_uv:0);
        }
        activePlan=nullptr;
        if(acquiring && seq.done>=1 && !seq.dsp_down) {
            clockHeld=true;
            service->setProperty("PlaybackPRMHeldForIsland",kOSBooleanTrue);
            IOLog("PianoAudio: holding TDM PRM clock across closes (LLCC ISLAND1 not reserved)\n");
        }
        if(releasing && !seq.undo_errors && !seq.dsp_down) {
            clockHeld=false;
            service->setProperty("PlaybackPRMHeldForIsland",kOSBooleanFalse);
        }
        acquiring=releasing=false;
        amps.closed(seq);
        if(uncertain) clockHeld=false;   // the cleanup at the next open releases it
        if(!clockHeld) releasePlaybackHardware();
    }
    void cleaned() { activePlan=nullptr; clockHeld=false; }
    void lost() { activePlan=nullptr; clockHeld=acquiring=releasing=false; }
    void streamStarted() { playbackFilterReset(); }
    unsigned fill(void *slot,const Sm8750OutputSink &sink,uint64_t hostTime) {
        // The device's stereo goes into the slot's second half and is spread from the front: each frame is read before it is overwritten.
        auto *dst=static_cast<int16_t *>(slot), *stereo=dst+2*periodFrames;
        const unsigned pulled=sink.pull(sink.context,stereo,periodFrames,hostTime);
        const unsigned n=pulled<periodFrames?pulled:periodFrames;
        IOLock *l=loadLock();
        IOLockLock(l);
        const int32_t gain=mute?0:piano_output_volume_q15(int(volume));
        IOLockUnlock(l);
        const unsigned *route=piano_speaker_route_for(__atomic_load_n(&speakerDegrees,__ATOMIC_ACQUIRE));
        for(unsigned j=0;j<n;++j,dst+=4)
            piano_speaker_frame(dst,piano_output_scale_sample(stereo[2*j],gain),piano_output_scale_sample(stereo[2*j+1],gain),route);
        return n;
    }
    void postFill(void *slot,unsigned frames) { playbackFilter(static_cast<int16_t *>(slot),frames); }
};

// What Sm8750Dp said last, under the lock.
IOService *displayPort;
IONotifier *dpNotifier;
Sm8750DpSound sound;
Sm8750PcmDisplay display;
void askDisplayPort(Sm8750DpDisplayOp op,bool on);
struct Display {
    static constexpr const char *kName="display", *kTag="display ", *kProperties="DisplayPlayback";
    static constexpr uint32_t kTokens=0x40000000, kPort=AR_PORT_DATA+2;
    static constexpr unsigned kOffset=2*pcmDirectionBytes;
    static_assert(kOffset+pcmDirectionBytes<=pcmBytes,"the display's window must be mapped");
    bool asked=false;

    bool usable() const { return sound==kSm8750DpSoundReady || sound==kSm8750DpSoundOn; }
    bool prepare() { return preparePcmWindow(); }
    void release() {}
    void plan(ArPlaybackPlan &p) {
        ar_display_defaults(&p);
        p.owner=this; p.sink_on=linkOn; p.sink_off=linkOff;
    }
    const ArStep *steps(bool,unsigned *count) { return ar_display_steps(count); }
    void closed(const ArSeq &,bool) {}
    void cleaned() {}
    void lost() {}
    void streamStarted() {}
    // The DSP takes 24 bits at the bottom of 32, the HAL's are at the top.
    unsigned fill(void *slot,const Sm8750OutputSink &sink,uint64_t hostTime) {
        const unsigned pulled=sink.pull(sink.context,slot,periodFrames,hostTime);
        const unsigned n=pulled<periodFrames?pulled:periodFrames;
        auto *sample=static_cast<int32_t *>(slot);
        for(unsigned i=0;i<2*n;++i) sample[i]>>=8;
        return n;
    }
    void postFill(void *,unsigned) {}
private:
    static Sm8750DpSound now() {
        IOLock *l=loadLock();
        IOLockLock(l);
        const Sm8750DpSound s=sound;
        IOLockUnlock(l);
        return s;
    }
    // Pending until Sm8750Dp's thread has done it and said so.
    static int linkOn(void *owner) {
        auto *self=static_cast<Display *>(owner);
        const Sm8750DpSound s=now();
        if(s==kSm8750DpSoundOn) return 0;
        if(s!=kSm8750DpSoundReady) return -1;
        if(!self->asked) askDisplayPort(kSm8750DpSoundRun,self->asked=true);
        return ArLocalPending;
    }
    static int linkOff(void *owner) {
        auto *self=static_cast<Display *>(owner);
        if(self->asked) askDisplayPort(kSm8750DpSoundRun,self->asked=false);
        return now()==kSm8750DpSoundOn?ArLocalPending:0;
    }
};

Playback<Env,Speaker> speakerPlayback;
Playback<Env,Display> displayPlayback;

int ampsOnProtectedTrue(void *) { return ampsOnWithProtection(true); }
int ampsOnProtectedFalse(void *) { return ampsOnWithProtection(false); }
int ampsOnJob(void *context) {
    auto *spk = static_cast<Speaker *>(context);
    const bool verified = spk && spk->activePlan && spk->activePlan->prot_verified != 0;
    if (hasHardwareAction(ampsOnProtectedTrue)) return runHardwareAction(ampsOnProtectedTrue, nullptr);
    if (hasHardwareAction(ampsOnProtectedFalse)) return runHardwareAction(ampsOnProtectedFalse, nullptr);
    return runHardwareAction(verified ? ampsOnProtectedTrue : ampsOnProtectedFalse, nullptr);
}

void running(void *,int out,int input) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    if(!lifecycle.acceptsRequests()) { IOLockUnlock(l); return; }
    speakerPlayback.requestLocked(out);
    pianocapture::requestLocked(input);
    wakeLocked(l); IOLockUnlock(l);
}
unsigned play(void *,const int16_t *,unsigned count) {
    IOLock *l=loadLock();
    if(!l) return 0;
    IOLockLock(l);
    if(lifecycle.acceptsRequests()) speakerPlayback.dropLocked(count);
    IOLockUnlock(l);
    return 0;
}
void bindOutput(void *,const Sm8750OutputSink *sink) {
    IOLock *l=loadLock();
    if(!l) return;
    speakerPlayback.bind(sink);
}
const Sm8750PcmTransport transport={"Piano AudioReach",nullptr,periodFrames*depth,240u*4u,
                                    running,play,capture,control,inputControl,bindOutput};
void displayRunning(void *,int out,int) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    if(!lifecycle.acceptsRequests()) { IOLockUnlock(l); return; }
    displayPlayback.requestLocked(out);
    wakeLocked(l); IOLockUnlock(l);
}
void bindDisplayOutput(void *,const Sm8750OutputSink *sink) {
    IOLock *l=loadLock();
    if(!l) return;
    displayPlayback.bind(sink);
}
const Sm8750PcmTransport displayTransport={"Piano AudioReach DisplayPort",nullptr,periodFrames*depth,0,
                                           displayRunning,nullptr,nullptr,nullptr,nullptr,bindDisplayOutput};

// Sm8750Dp's thread. The link and its clock stay up until this returned: the DSP's graph closes first.
void soundChanged(void *,Sm8750DpSound to,const Sm8750DpDisplay *shown) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    const bool was=sound!=kSm8750DpSoundNone, is=to!=kSm8750DpSoundNone;
    sound=to;
    if(is && !was && shown) {
        ++display.generation;
        display.product=shown->product;
        display.serial=shown->serial;
        strlcpy(display.vendor,shown->vendor,sizeof display.vendor);
        strlcpy(display.name,shown->name,sizeof display.name);
    }
    wakeLocked(l);
    if(!displayPlayback.route.usable()) {
        // Linux waits as long for its audio driver (dp_display.c, msm_dp_display_audio_notify_disable).
        uint64_t deadline;
        clock_interval_to_deadline(5000,kMillisecondScale,&deadline);
        while(displayPlayback.open &&
              IOLockSleepDeadline(l,&displayPlayback.open,deadline,THREAD_UNINT)!=THREAD_TIMED_OUT) {}
    }
    IOService *svc=lifecycle.acceptsRequests()?service:nullptr;
    if(svc) svc->retain();
    IOLockUnlock(l);
    if(svc) {
        if(is!=was) svc->messageClients(kIOMessageServicePropertyChange);
        svc->release();
    }
}
void askDisplayPort(Sm8750DpDisplayOp op,bool on) {
    if(!displayPort) return;
    static constexpr Sm8750DpSoundClient client={soundChanged};
    Sm8750DpDisplayRequest request={};
    request.size=sizeof request;
    request.version=kSm8750DpDisplayVersion;
    request.op=op;
    request.on=on;
    request.soundClient=&client;
    displayPort->callPlatformFunction(kSm8750DpDisplayFunction,false,&request,nullptr,nullptr,nullptr);
}
bool displayPortFound(void *,void *,IOService *found,IONotifier *) {
    if(!displayPort) {
        found->retain();
        displayPort=found;
        askDisplayPort(kSm8750DpAttachSound,false);
    }
    return true;
}
void packet(const Message &m) {
    if(probe.state!=SpfReady) {
        const unsigned replies=probe.answers+probe.errors+probe.ignored;
        const int result=gpr_spf_receive(&probe,m.bytes,m.size);
        if(probe.state==SpfIdle) probeDeadline=probeSentAt+spfPauseMs;
        if(!replies || result==SpfIsReady) {
            GprPacket packet={};
            const int decoded=gpr_decode(m.bytes,m.size,&packet);
            IOLog("PianoAudio: SPF rx decode %d result %d opcode %#x token %u dst_port %#x status %#x\n",
                  decoded,result,packet.opcode,packet.token,packet.dst_port,probe.last_status);
        }
        return;
    }
    ArAnswer answer={};
    int kind=ar_parse(m.bytes,m.size,&answer);
    if(answer.src_domain!=GPR_DOMAIN_ADSP || answer.dst_domain!=GPR_DOMAIN_APPS) return;
    if(rtPending && answer.dst_port==AR_PORT_APM && answer.token==rtToken &&
       kind==ArBasicResult && answer.result_opcode==AR_OP_SET_CFG) {
        rtPending=false;
        if(rtIsDap) {
            if(answer.status==0) {
                dapAppliedQ4=rtDapQ4;
                dapAppliedEnable=rtDapEnable;
                dapRetry=false;
                if(service) {
                    service->setProperty("DolbyDapLevelQ4",uint64_t(int64_t(dapAppliedQ4)),64);
                    service->setProperty("DolbyDapEnabled",dapAppliedEnable?kOSBooleanTrue:kOSBooleanFalse);
                }
            } else {
                dapRetry=true;
                IOLog("PianoAudio: DAP_PREGAIN update failed status=%#x\n",answer.status);
            }
        } else {
            if(answer.status==0) {
                lastBatUv=rtBatUv;
                if(service) service->setProperty("SpeakerBatVoltageUv",lastBatUv,32);
            } else {
                IOLog("PianoAudio: FourSemi battery update failed status=%#x\n",answer.status);
            }
        }
        return;
    }
    speakerPlayback.packet(m.bytes,m.size,m.rxTime,answer,kind);
    displayPlayback.packet(m.bytes,m.size,m.rxTime,answer,kind);
    pianocapture::packet(m.bytes,m.size,answer,kind);
}
void worker(void *,wait_result_t) {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    IOService *svc=service;
    const bool canAnnounce=svc!=nullptr && lifecycle.acceptsCallbacks() && !lifecycle.exitRequested();
    IOLockUnlock(l);
    if(canAnnounce) {
        svc->setProperty("PlaybackStartupPhase","waiting for channel registration");
        IOLog("PianoAudio: playback worker entered\n");
    }
    IOLockLock(l);
    while(!gChannelRegistrationComplete && !lifecycle.exitRequested())
        IOLockSleep(l,&gChannelRegistrationComplete,THREAD_UNINT);
    const bool registered=channel!=nullptr && !lifecycle.exitRequested() &&
                          lifecycle.acceptsCallbacks() && svc!=nullptr;
    Sm8750AdspChannel *ch=channel;
    if(!registered) {
        // Channel registration failed or start rolled back; keep the global lock allocated.
        // If the waiter already timed out, this exiting worker completes finalization.
        available=false;
        inputAvailable=false;
        IOService *toRelease=lifecycle.finishWorkerExit()?finalizeStoppedLocked():nullptr;
        IOLockWakeup(l,&workerExitWait,false);
        IOLockUnlock(l);
        IOLog("PianoAudio: initialization gate released, channel registered=0\n");
        if(toRelease) toRelease->release();
        return;
    }
    IOLockUnlock(l);
    IOLog("PianoAudio: initialization gate released, channel registered=1\n");
    uint64_t periodTicks=0;
    nanoseconds_to_absolutetime(uint64_t(periodFrames)*1000000000ULL/48000ULL,&periodTicks);
    svc->setProperty("PlaybackStartupPhase","waiting for channel up");
    const bool captureResources=pianocapture::initialize(svc,l,ch,wake);
    bool spfAnnounced=false;
    uint64_t dspCheck=0, droppedSeen=0;
    Sm8750AdspHealth health={};
    for(;;) {
        bool has;
        DspLink seen;
        uint64_t dropped;
        IOLockLock(l);
        if(lifecycle.exitRequested()) {
            IOLockUnlock(l);
            pianocapture::disconnect(true);
            cancelHardwareJobs();
            speakerPlayback.resetOnWorkerExit();
            displayPlayback.resetOnWorkerExit();
            ampsOff(nullptr);
            releaseAmpPreset();
            releaseAudioTuning();
            IOLockLock(l);
            available=false;
            inputAvailable=false;
            IOService *toRelease=lifecycle.finishWorkerExit()?finalizeStoppedLocked():nullptr;
            IOLockWakeup(l,&workerExitWait,false);
            IOLockUnlock(l);
            if(toRelease) toRelease->release();
            return;
        }
        has=rx.pop(workerRxMsg); seen=link; dropped=rx.dropped+rxOversize;
        IOLockUnlock(l);
        if(dropped!=droppedSeen) {
            droppedSeen=dropped;
            svc->setProperty("AdspReceiveDropped",dropped,64);
        }
        const uint64_t now=nowMs();
        if(now>=dspCheck) { sm8750_adsp_health(&health); dspCheck=now+100; }
        const unsigned events=dsp.observe(seen,health.fatal_reports,health.fatal!=0);
        if(events&DspSession::Lost) {
            IOLog("PianoAudio: DSP state lost (channel %s, fatal reports %u%s): graphs unwound, rebuilt on the next link\n",
                  seen.up?"up":"down",health.fatal_reports,health.fatal?", fatal now":"");
            speakerPlayback.lost();
            displayPlayback.lost();
            pianocapture::disconnect(true);
            rtPending=false;
            nextBatCheckMs=0;
            svc->setProperty("PlaybackStartupPhase","waiting for the DSP to come back");
            svc->setProperty("CaptureStartupPhase","waiting for the DSP to come back");
        }
        if(events&DspSession::Back) {
            IOLog("PianoAudio: adsp_apps link up: probing SPF\n");
            gpr_spf_init(&probe,GPR_PORT_APM,0);
            probeDeadline=0; spfAnnounced=false;
            speakerPlayback.back();
            displayPlayback.back();
            pianocapture::reconnect();
            svc->setProperty("PlaybackStartupPhase","probing SPF");
        }
        if(has) packet(workerRxMsg);
        if(!dsp.down && probe.state!=SpfReady && now>=probeDeadline) {
            if(probe.state==SpfWaiting) gpr_spf_timeout(&probe);
            uint8_t message[GPR_HEADER_BYTES];
            const unsigned bytes=gpr_spf_next(&probe,message);
            if(bytes) {
                const int result=sm8750_adsp_send(ch,message,bytes);
                if(probe.queries==1) {
                    IOLog("PianoAudio: first SPF enqueue rc %d token %u port %#x bytes %u\n",result,probe.token,probe.port,bytes);
                    svc->setProperty("PlaybackFirstSpfEnqueueResult",uint64_t(uint32_t(result)),32);
                }
                svc->setProperty("PlaybackSpfQueries",probe.queries,32);
                if(result) gpr_spf_timeout(&probe);
                probeSentAt=now;
                probeDeadline=now+(result?spfPauseMs:answerMs);
            }
        }
        if(!dsp.down && !spfAnnounced && probe.state==SpfReady) {
            spfAnnounced=true;
            const bool tuningLoaded=loadAudioTuning();
            svc->setProperty("AudioTuningLoaded",tuningLoaded?kOSBooleanTrue:kOSBooleanFalse);
            svc->setProperty("SpeakerProtCapable",audioTuningHasSpeakerProt()?kOSBooleanTrue:kOSBooleanFalse);
            svc->setProperty("DolbyDapCapable",audioTuningHasDap()?kOSBooleanTrue:kOSBooleanFalse);
            svc->setProperty("MicDspCapable",audioTuningHasMicDsp()?kOSBooleanTrue:kOSBooleanFalse);
            if(captureResources) svc->setProperty("CaptureStartupPhase","idle");
            const bool amplifiers=speakerPlayback.route.probe();
            svc->setProperty("PlaybackStartupPhase","ready");
            IOLog("PianoAudio: AudioReach transports ready (amplifiers %s, tuning=%d prot=%d dap=%d micDsp=%d)\n",
                  amplifiers?"ready":"probed again at the next open",
                  tuningLoaded,audioTuningHasSpeakerProt(),audioTuningHasDap(),audioTuningHasMicDsp());
        }
        const bool ready=!dsp.down && spfAnnounced;
        if(rtPending && now>=rtDeadline) {
            rtPending=false;
            if(rtIsDap) dapRetry=true;
            IOLog("PianoAudio: runtime %s command timed out\n",rtIsDap?"DAP_PREGAIN":"FSM_BATTERY");
        }
        const bool allowCmd=!rtPending;
        speakerPlayback.run(now,ready,allowCmd && !pianocapture::commandPending() && !displayPlayback.commandPending(),periodTicks);
        displayPlayback.run(now,ready,allowCmd && !pianocapture::commandPending() && !speakerPlayback.commandPending(),periodTicks);
        if(probe.state==SpfReady || pianocapture::active())
            pianocapture::advance(now,allowCmd && !speakerPlayback.commandPending() && !displayPlayback.commandPending());
        const bool protNow=speakerPlayback.isProtVerified();
        const bool dapNow=speakerPlayback.isDapReady();
        if(protNow!=publishedProt) {
            publishedProt=protNow;
            svc->setProperty("SpeakerProtectionActive",protNow?kOSBooleanTrue:kOSBooleanFalse);
            svc->setProperty("SpeakerGainCap",uint32_t(protNow?FS19XX_GAIN_CAP_PROTECTED:FS19XX_GAIN_CAP),32);
        }
        if(dapNow!=publishedDap) {
            publishedDap=dapNow;
            svc->setProperty("DolbyDapActive",dapNow?kOSBooleanTrue:kOSBooleanFalse);
        }
        if(ready && !rtPending && !speakerPlayback.commandPending() &&
           !displayPlayback.commandPending() && !pianocapture::commandPending()) {
            if(dapNow) {
                IOLockLock(l);
                const bool dirty=dapDirty;
                const int32_t target=dapTargetQ4;
                if(dirty) dapDirty=false;
                IOLockUnlock(l);
                if(dirty || dapRetry) {
                    const uint32_t en=target>AR_DAP_BYPASS_LEVEL?1u:0u;
                    const int incEn=(dapRetry || en!=dapAppliedEnable)?1:0;
                    if(incEn || target!=dapAppliedQ4) {
                        rtToken=0x30000000u+(++rtSerial&0x0fffffffu);
                        const uint32_t n=ar_dap_level_packet(workerRtPkt,sizeof workerRtPkt,AR_PORT_APM,rtToken,target,incEn,en);
                        if(n && !sm8750_adsp_send(ch,workerRtPkt,n)) {
                            rtPending=true; rtIsDap=true; rtDapQ4=target; rtDapEnable=en; rtDeadline=now+answerMs;
                        } else {
                            dapRetry=true;
                        }
                    }
                }
            }
            if(!rtPending && protNow) {
                const uint32_t interval=speakerPlayback.bsgIntervalMs();
                const uint32_t stepUv=speakerPlayback.bsgVoltageStepUv();
                if(interval>=100u && interval<=60000u && now>=nextBatCheckMs) {
                    nextBatCheckMs=now+interval;
                    uint32_t uv=0;
                    readBatteryForAudio(&uv,nullptr);
                    if(uv && (lastBatUv==0 || (uv>lastBatUv?uv-lastBatUv:lastBatUv-uv)>=stepUv)) {
                        rtToken=0x30000000u+(++rtSerial&0x0fffffffu);
                        const uint32_t n=ar_foursemi_battery_packet(workerRtPkt,sizeof workerRtPkt,AR_PORT_APM,rtToken,uv,0,0);
                        if(n && !sm8750_adsp_send(ch,workerRtPkt,n)) {
                            rtPending=true; rtIsDap=false; rtBatUv=uv; rtDeadline=now+answerMs;
                        }
                    }
                }
            }
        }
        publishReady(svc,ready,ready && pianocapture::usable());
        IOLockLock(l);
        // Run a pending new open after its previous graph has finished unwinding.
        bool needStart=(available && (speakerPlayback.wantsStartLocked() || displayPlayback.wantsStartLocked())) ||
                       (inputAvailable && !pianocapture::active() && pianocapture::needsStartLocked());
        if(!wakeup && !rx.count && !needStart && !lifecycle.exitRequested()) {
            const bool active=speakerPlayback.active() || displayPlayback.active() || pianocapture::active();
            if(active || (link.up && !dsp.down && probe.state!=SpfReady)) {
                const unsigned waitMs=active?10:100;
                const uint64_t sleepStart=nowMs();
                uint64_t deadline;
                clock_interval_to_deadline(waitMs,kMillisecondScale,&deadline);
                IOLockSleepDeadline(l,&wakeup,deadline,THREAD_UNINT);
                const uint64_t wokeAt=nowMs();
                if(wokeAt>sleepStart+waitMs+1500) {
                    const uint64_t slept=wokeAt-sleepStart;
                    speakerPlayback.slept(slept);
                    displayPlayback.slept(slept);
                    if(probeDeadline) probeDeadline+=slept;
                }
            } else IOLockSleep(l,&wakeup,THREAD_UNINT);
        }
        wakeup=false; IOLockUnlock(l);
    }
}
void stopRuntime() {
    IOLock *l=loadLock();
    if(!l) return;
    IOLockLock(l);
    const AudioStopPlan plan=lifecycle.beginStop();
    if(plan.clearReady) {
        available=false;
        inputAvailable=false;
        wakeLocked(l);
    }
    IOLockUnlock(l);
    if(!plan.waitWorker && !plan.finalizeNow) return;
    IOService *toRelease=nullptr;
    bool timedOut=false;
    IOLockLock(l);
    if(lifecycle.shouldWaitForWorker()) {
        lifecycle.requestWorkerExit();
        available=false;
        inputAvailable=false;
        IOLockWakeup(l,&gChannelRegistrationComplete,true);
        wakeLocked(l);
        if(waitForWorkerExitLocked(l)) {
            toRelease=finalizeStoppedLocked();
        } else if(lifecycle.shouldWaitForWorker()) {
            lifecycle.deferFinalize();
            timedOut=true;
        }
    } else if(lifecycle.canFinalizeStop()) {
        toRelease=finalizeStoppedLocked();
    }
    IOLockUnlock(l);
    if(timedOut)
        IOLog("PianoAudio: worker exit timed out; deferring finalize until worker exits\n");
    else if(toRelease)
        toRelease->release();
}
}
extern "C" const Sm8750PcmTransport *sm8750_pcm_dsp() {
    IOLock *l=loadLock();
    if(!l) return nullptr;
    IOLockLock(l);
    const bool ready=lifecycle.hasActiveTransport(available,inputAvailable);
    IOLockUnlock(l);
    return ready?&transport:nullptr;
}
extern "C" const Sm8750PcmTransport *sm8750_pcm_display(Sm8750PcmDisplay *shown) {
    IOLock *l=loadLock();
    if(!l) return nullptr;
    IOLockLock(l);
    *shown=display;
    const bool there=lifecycle.acceptsRequests() && sound!=kSm8750DpSoundNone;
    IOLockUnlock(l);
    return there?&displayTransport:nullptr;
}
class PianoAudio : public IOService {
    OSDeclareDefaultStructors(PianoAudio);
public:
    IOReturn setProperties(OSObject *properties) override {
        auto *dict=OSDynamicCast(OSDictionary,properties);
        auto *value=dict?dict->getObject(speakerRotationKey):nullptr;
        if(!value) return IOService::setProperties(properties);
        auto *number=OSDynamicCast(OSNumber,value);
        if(!number || dict->getCount()!=1) return kIOReturnBadArgument;
        if(callerPrivilege(current_task())==CallerPrivilege::None) return kIOReturnNotPrivileged;
        const uint64_t degrees=number->unsigned64BitValue();
        if(degrees>270 || !piano_speaker_rotation_valid(uint32_t(degrees))) return kIOReturnBadArgument;
        lockForArbitration();
        const bool published=setProperty(speakerRotationKey,degrees,32);
        if(published) __atomic_store_n(&speakerDegrees,uint32_t(degrees),__ATOMIC_RELEASE);
        unlockForArbitration();
        return published?kIOReturnSuccess:kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        if(!IOService::start(provider)) return false;
        IOLock *l=acquireLock();
        if(!l) return false;
        IOLockLock(l);
        if(!lifecycle.beginStart()) {
            IOLockUnlock(l);
            return false;
        }
        const uint64_t myToken=lifecycle.startToken();
        // Retain before launching worker() so service remains valid across
        // synchronous callbacks, registration rollback, and stop timeouts.
        retain();
        lifecycle.setRetained(true);
        service=this;
        channel=nullptr;
        gChannelRegistrationComplete=false;
        rx={}; rxOversize=0;
        link={};
        wakeup=available=inputAvailable=servicePublished=false;
        ::probe={};
        probeDeadline=probeSentAt=0;
        dsp={};
        speakerPlayback={};
        displayPlayback={};
        sound=kSm8750DpSoundNone;
        display={};
        IOLockUnlock(l);
        setProperty("PlaybackStartupPhase","starting worker");
        setProperty("PlaybackTransportReady",kOSBooleanFalse);
        setProperty("CaptureTransportReady",kOSBooleanFalse);
        setProperty("PlaybackGainQ15",uint64_t(piano_output_volume_q15(int(volume))),32);
        IOLockLock(l);
        if(!lifecycle.isActiveStartSession(myToken) || lifecycle.state()!=AudioLifecycle::Starting) {
            IOService *toRelease=lifecycle.isActiveStartSession(myToken)?finalizeStoppedLocked():nullptr;
            IOLockUnlock(l);
            if(toRelease) toRelease->release();
            return false;
        }
        lifecycle.setWorkerStarted(true);
        IOLockUnlock(l);
        thread_t th=THREAD_NULL;
        if(kernel_thread_start(worker,nullptr,&th)!=KERN_SUCCESS) {
            IOLockLock(l);
            if(!lifecycle.isActiveStartSession(myToken)) {
                IOLockUnlock(l);
                return false;
            }
            lifecycle.setWorkerStarted(false);
            IOService *toRelease=nullptr;
            if(lifecycle.state()==AudioLifecycle::Starting) {
                toRelease=lifecycle.takeRetained()?service:nullptr;
                service=nullptr;
                channel=nullptr;
                gChannelRegistrationComplete=false;
                lifecycle.abortStartBeforeWorker();
            } else {
                toRelease=finalizeStoppedLocked();
            }
            IOLockWakeup(l,&workerExitWait,false);
            IOLockUnlock(l);
            if(toRelease) toRelease->release();
            return false;
        }
        thread_deallocate(th);
        static const Sm8750AdspClient client={linkState,receive};
        // The contract may notify synchronously and retains registered clients for the boot.
        Sm8750AdspChannel *registered=sm8750_adsp_channel("adsp_apps",GPR_MAX_PACKET,16,0,&client,nullptr);
        IOService *toRelease=nullptr;
        bool timedOut=false;
        IOLockLock(l);
        if(!lifecycle.isActiveStartSession(myToken)) {
            // Concurrent stop() already finalized this session back to Stopped
            // (or a newer start() took over); never touch global registration state.
            IOLockUnlock(l);
            return false;
        }
        channel=registered;
        gChannelRegistrationComplete=true;
        if(!registered) {
            lifecycle.beginStartRollback();
            lifecycle.requestWorkerExit();
            IOLockWakeup(l,&gChannelRegistrationComplete,true);
            wakeLocked(l);
            if(waitForWorkerExitLocked(l)) {
                toRelease=finalizeStoppedLocked();
            } else if(lifecycle.shouldWaitForWorker()) {
                lifecycle.deferFinalize();
                timedOut=true;
            }
            IOLockUnlock(l);
            if(timedOut)
                IOLog("PianoAudio: worker exit timed out during start rollback; deferring finalize\n");
            else if(toRelease)
                toRelease->release();
            return false;
        }
        lifecycle.markRunning();
        if(!lifecycle.acceptsRequests()) {
            // Concurrent stop() entered Stopping while sm8750_adsp_channel() ran.
            lifecycle.requestWorkerExit();
            IOLockWakeup(l,&gChannelRegistrationComplete,true);
            wakeLocked(l);
            if(waitForWorkerExitLocked(l)) {
                toRelease=finalizeStoppedLocked();
            } else if(lifecycle.shouldWaitForWorker()) {
                lifecycle.deferFinalize();
                timedOut=true;
            }
            IOLockUnlock(l);
            if(timedOut)
                IOLog("PianoAudio: worker exit timed out during concurrent stop; deferring finalize\n");
            else if(toRelease)
                toRelease->release();
            return false;
        }
        IOLockWakeup(l,&gChannelRegistrationComplete,true);
        IOLockUnlock(l);
        if(OSDictionary *match=serviceMatching(kSm8750DpClass)) {
            dpNotifier=addMatchingNotification(gIOPublishNotification,match,displayPortFound,nullptr);
            match->release();
        }
        return true;
    }
    void stop(IOService *provider) override {
        if(dpNotifier) { dpNotifier->remove(); dpNotifier=nullptr; }
        OSSafeReleaseNULL(displayPort);
        stopRuntime();
        IOService::stop(provider);
    }
};
OSDefineMetaClassAndStructors(PianoAudio,IOService)
