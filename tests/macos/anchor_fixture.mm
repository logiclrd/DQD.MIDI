// Explicitly test-only dynamic image: shares the same anchor implementation,
// but does not claim production API, context or traffic qualification.
#include "anchor.hpp"
#include <pthread.h>
#include <atomic>

using namespace dm_macos;
namespace {
std::atomic<unsigned> services{0};
void service() noexcept {++services;}
void notice(const MIDINotification*) noexcept {}
void lost(dm_error) noexcept {}
dm_status inject_failure(dm_error* error) noexcept {
    *error=local_error(DM_FAILED,"controlled failure after native anchor client creation");
    return DM_FAILED;
}
dm_status inject_later_304(dm_error* error) noexcept {
    *error=os_error(-304,"controlled OSStatus -304 after native anchor client creation");
    return DM_FAILED;
}
}
extern "C" DM_EXPORT dm_status b3_prepare(dm_error* e) noexcept {
    return prepare_process({notice,service,lost},reinterpret_cast<const void*>(&b3_prepare),e);
}
extern "C" DM_EXPORT dm_status b3_prepare_fail(dm_error* e) noexcept {
    return prepare_process({notice,service,lost,inject_failure},reinterpret_cast<const void*>(&b3_prepare_fail),e);
}
extern "C" DM_EXPORT dm_status b3_prepare_fail_304(dm_error* e) noexcept {
    return prepare_process({notice,service,lost,inject_later_304},reinterpret_cast<const void*>(&b3_prepare_fail_304),e);
}
extern "C" DM_EXPORT dm_status b3_identity(uint32_t* client,uint64_t* thread,dm_error* e) noexcept {
    *client=0;*thread=0;
    Anchor* anchor=nullptr;
    auto rc=require_process(&anchor,e);
    if(rc!=DM_OK)return rc;
    auto read=[&]() noexcept {
        *client=anchor->client();
        (void)pthread_threadid_np(nullptr,thread);
    };
    if(!anchor->invoke(read))return DM_FAILED;
    return DM_OK;
}
extern "C" DM_EXPORT unsigned b3_services() noexcept {return services.load();}
