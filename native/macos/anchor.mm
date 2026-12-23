#include "anchor.hpp"
#include "client_start.hpp"
#include <Foundation/Foundation.h>
#include <dlfcn.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <new>

namespace dm_macos {
namespace {
dm_error diagnostic(uint32_t domain,int64_t code,const char* stage) noexcept {
    dm_error result{};
    result.domain=domain;result.code=code;
    result.length=static_cast<uint32_t>(std::min(std::strlen(stage),size_t(DM_TEXT)));
    std::memcpy(result.text,stage,result.length);
    return result;
}
struct Process {
    std::mutex mutex;
    Anchor* anchor=nullptr;
};
// An allocated, never destructed process state avoids static-destruction
// races with the permanently running worker or provider-held blocks.
Process* process() noexcept {
    static Process* const value=new(std::nothrow) Process;
    return value;
}
}
dm_error local_error(dm_status status,const char* stage) noexcept {return diagnostic(DM_DOMAIN_ABI,status,stage);}
dm_error os_error(OSStatus status,const char* stage) noexcept {return diagnostic(DM_DOMAIN_OSSTATUS,status,stage);}

void Anchor::fail(dm_error e) noexcept {
    std::lock_guard lock(state_mutex_);
    phase_=Phase::Failed;error_=e;state_cv_.notify_all();
}
void Anchor::perform(void* p) noexcept {
    static_cast<Anchor*>(p)->service();
}
void Anchor::service() noexcept {
    // A native API may service its run loop recursively. Do not execute
    // the stack-owned request or context maintenance recursively.
    if(servicing_){service_again_=true;return;}
    servicing_=true;
    @autoreleasepool {
        {
            std::lock_guard lock(state_mutex_);
            if(phase_==Phase::Starting){
                // This sentinel is executed by CFRunLoop, not merely after
                // client creation. Successful prep therefore has a serviced
                // loop already entered before it can return.
                if(client_)phase_=Phase::Ready;
                else {phase_=Phase::Failed;error_=local_error(DM_FAILED,"CoreMIDI anchor returned no client");}
                state_cv_.notify_all();
            }
        }
        Job* current=nullptr;
        {
            std::lock_guard lock(jobs_mutex_);
            current=job_;
            job_=nullptr;
        }
        if(current) {
            current->execute(current->argument);
            std::lock_guard lock(jobs_mutex_);
            current->complete=true;jobs_cv_.notify_all();
        }
        if(hooks_.service)hooks_.service();
    }
    servicing_=false;
    if(service_again_){service_again_=false;kick();}
}
void Anchor::run() noexcept {
    @autoreleasepool {
        loop_=CFRunLoopGetCurrent();
        if(loop_)CFRetain(loop_);
        CFRunLoopSourceContext context{};
        context.info=this;context.perform=perform;
        if(loop_)source_=CFRunLoopSourceCreate(nullptr,0,&context);
        if(!source_) {
            if(loop_){CFRelease(loop_);loop_=nullptr;}
            fail(local_error(DM_FAILED,"CFRunLoopSourceCreate (CoreMIDI anchor)"));
        }
        else {
            CFRunLoopAddSource(loop_,source_,kCFRunLoopDefaultMode);
            {
                std::lock_guard lock(state_mutex_);
                native_attempted_=true;
            }
            auto* self=this;
            // Only initial activation, on the already-pinned owner thread.
            // No initialized client, manager or registry operation is retried.
            const auto creation=client_start::run([&](std::size_t,int) noexcept {
                MIDIClientRef candidate=0;
                const auto rc=MIDIClientCreateWithBlock(CFSTR("DQD.MIDI process anchor"),&candidate,^(const MIDINotification* note){
                    // The executable image and self outlive all provider blocks,
                    // including those held by a failed initial create.
                    if(self->hooks_.notify)self->hooks_.notify(note);
                });
                return client_start::Attempt{rc,candidate};
            },[](int delay){std::this_thread::sleep_for(std::chrono::milliseconds(delay));});
            // Preserve a nonzero ref even on failure; native activation might
            // be partial, and neither disposal nor another attempt is safe.
            client_=creation.last.client;
            if(creation.last.status){
                char stage[160];
                (void)std::snprintf(stage,sizeof stage,"MIDIClientCreateWithBlock (process anchor; %zu attempt(s); %s)",
                    creation.attempts,client_start::name(creation.result));
                fail(os_error(creation.last.status,stage));
            }
            else if(!client_)fail(local_error(DM_FAILED,"MIDIClientCreateWithBlock (process anchor) returned no client"));
            else if(hooks_.initialize) {
                dm_error e{};
                if(hooks_.initialize(&e)!=DM_OK)fail(e);
            }
            // If native initialization partially activated CoreMIDI, never
            // destroy/recreate last infrastructure to retry; service the
            // anchor's loop for the lifetime of this failed process state.
            CFRunLoopSourceSignal(source_);
            CFRunLoopRun();
            auto e=local_error(DM_HISTORY,"CoreMIDI anchor run loop unexpectedly exited");
            fail(e);
            if(hooks_.lost)hooks_.lost(e);
            // Do not free the loop/source or dispose the client: a callback
            // may still wake/access the process anchor even on failure.
        }
        {
            std::lock_guard lock(jobs_mutex_);
            worker_exited_=true;jobs_cv_.notify_all();
        }
        {
            std::lock_guard lock(state_mutex_);
            stopped_=true;state_cv_.notify_all();
        }
    }
}
dm_status Anchor::start(const void* address,dm_error* e) noexcept {
    // Hold an independent loader reference before the first permanent thread
    // or provider block can execute. Intentionally never dlclose after the
    // first CoreMIDI call, including a partial activation failure.
    Dl_info info{};
    if(!dladdr(address,&info)||!info.dli_fname) {
        fail(local_error(DM_FAILED,"dladdr (CoreMIDI module residency)"));
        return status(e);
    }
    image_=dlopen(info.dli_fname,RTLD_NOW|RTLD_LOCAL);
    if(!image_) {
        auto message=dlerror();
        fail(local_error(DM_FAILED,message?message:"dlopen (CoreMIDI module residency)"));
        return status(e);
    }
    try {worker_=std::thread([this]{run();});}
    catch(...) {
        fail(local_error(DM_FAILED,"start CoreMIDI owner thread"));
        return status(e);
    }
    std::unique_lock lock(state_mutex_);
    state_cv_.wait(lock,[this]{return phase_!=Phase::Starting;});
    if(phase_==Phase::Ready)return DM_OK;
    *e=error_;
    return DM_FAILED;
}
dm_status Anchor::status(dm_error* e) noexcept {
    std::lock_guard lock(state_mutex_);
    if(phase_==Phase::Ready&&!stopped_)return DM_OK;
    if(phase_==Phase::Failed){*e=error_;return DM_FAILED;}
    *e=local_error(DM_INITIALIZATION_REQUIRED,"Call MidiContext.TryInitializeProcess before creating a macOS context");
    return DM_INITIALIZATION_REQUIRED;
}
bool Anchor::attempted_native_activation() noexcept {
    std::lock_guard lock(state_mutex_);
    return native_attempted_;
}
void Anchor::abandon_before_activation() noexcept {
    // Only caller is serialized process preparation and only before any
    // CoreMIDI API. Join before releasing the independent loader reference.
    if(worker_.joinable())worker_.join();
    if(image_)dlclose(image_);
    image_=nullptr;
}
void Anchor::kick() noexcept {
    if(source_){CFRunLoopSourceSignal(source_);CFRunLoopWakeUp(loop_);}
}
bool Anchor::submit(Job& job) noexcept {
    std::lock_guard admit(admission_);
    std::unique_lock lock(jobs_mutex_);
    if(worker_exited_)return false;
    job_=&job;kick();
    jobs_cv_.wait(lock,[&]{return job.complete||worker_exited_;});
    if(!job.complete)job_=nullptr;
    return job.complete;
}
dm_status prepare_process(AnchorHooks hooks,const void* address,dm_error* e) noexcept {
    auto* p=process();
    if(!p){*e=local_error(DM_FAILED,"allocate CoreMIDI process state");return DM_FAILED;}
    std::lock_guard lock(p->mutex);
    if(p->anchor)return p->anchor->status(e);
    Anchor* anchor=nullptr;
    try {anchor=new Anchor(hooks);}catch(...) {}
    if(!anchor){*e=local_error(DM_FAILED,"allocate CoreMIDI anchor");return DM_FAILED;}
    auto result=anchor->start(address,e);
    if(result==DM_OK||anchor->attempted_native_activation())p->anchor=anchor;
    else {anchor->abandon_before_activation();delete anchor;}
    return result;
}
dm_status require_process(Anchor** anchor,dm_error* e) noexcept {
    *anchor=nullptr;
    auto* p=process();
    if(!p){*e=local_error(DM_FAILED,"allocate CoreMIDI process state");return DM_FAILED;}
    // Serialize against preparation: a concurrent caller can only observe
    // its completed result, not an incomplete client/loop.
    std::lock_guard lock(p->mutex);
    if(!p->anchor){
        *e=local_error(DM_INITIALIZATION_REQUIRED,"Call MidiContext.TryInitializeProcess before creating a macOS context");
        return DM_INITIALIZATION_REQUIRED;
    }
    auto result=p->anchor->status(e);
    if(result==DM_OK)*anchor=p->anchor;
    return result;
}
}
