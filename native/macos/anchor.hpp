#pragma once

#include "dqd_midi.h"
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace dm_macos {

// Process-owned native infrastructure; no logical state or consumer lease.
// Its image, client, source and thread remain resident after activation.
struct AnchorHooks {
    void (*notify)(const MIDINotification*) noexcept;
    void (*service)() noexcept;
    void (*lost)(dm_error) noexcept;
    dm_status (*initialize)(dm_error*) noexcept=nullptr;
};

dm_error local_error(dm_status status,const char* stage) noexcept;
dm_error os_error(OSStatus status,const char* stage) noexcept;

class Anchor final {
    enum class Phase { Starting, Ready, Failed };
    const AnchorHooks hooks_;
    std::mutex state_mutex_;
    std::condition_variable state_cv_;
    Phase phase_=Phase::Starting;
    dm_error error_{};
    bool native_attempted_=false;
    bool stopped_=false;
    void* image_=nullptr;
    CFRunLoopRef loop_=nullptr;
    CFRunLoopSourceRef source_=nullptr;
    MIDIClientRef client_=0;
    std::thread worker_;

    // At most one stack-owned caller job is registered; other callers
    // serialize at admission. The worker never takes admission_.
    struct Job { void(*execute)(void*) noexcept; void* argument; bool complete=false; };
    std::mutex admission_, jobs_mutex_;
    std::condition_variable jobs_cv_;
    Job* job_=nullptr;
    bool worker_exited_=false;
    bool servicing_=false, service_again_=false; // owner-thread only

    static void perform(void*) noexcept;
    void service() noexcept;
    void run() noexcept;
    void fail(dm_error) noexcept;
    bool submit(Job&) noexcept;
public:
    explicit Anchor(AnchorHooks hooks) : hooks_(hooks) {}
    Anchor(const Anchor&)=delete;
    Anchor& operator=(const Anchor&)=delete;
    // Only called by the serialized preparation entry. The image address
    // must be an address inside the dynamic library (not a caller thunk).
    dm_status start(const void* image_address,dm_error*) noexcept;
    dm_status status(dm_error*) noexcept;
    void fail_closed(dm_error e) noexcept {fail(e);if(hooks_.lost)hooks_.lost(e);}
    bool attempted_native_activation() noexcept;
    // Destroy only an anchor that never reached CoreMIDI. No initialized
    // or partially activated CoreMIDI infrastructure is disposed/recreated.
    void abandon_before_activation() noexcept;
    MIDIClientRef client() const noexcept {return client_;}
    void kick() noexcept;
    template<class F> bool invoke(F& function) noexcept {
        Job job{[](void* p) noexcept {(*static_cast<F*>(p))();},&function};
        return submit(job);
    }
};

// Same native image => one process state, irrespective of managed load
// contexts. No CoreMIDI call or worker on a prerequisite check.
dm_status prepare_process(AnchorHooks,const void* image_address,dm_error*) noexcept;
dm_status require_process(Anchor**,dm_error*) noexcept;

}
