// Actual production native ABI; fresh process, no same-process CoreMIDI peer.
#include "dqd_midi.h"
#include <dlfcn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#include <array>
#include <thread>
#include <chrono>
#include <mach/mach.h>
#include <time.h>
#include <cstdio>
#include <cstdlib>

namespace {
unsigned assertions=0;
#define CHECK(x) do{++assertions;if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
using Bootstrap=dm_status(*)(uint32_t,uint32_t,dm_api*);
unsigned thread_count() {
    thread_act_array_t threads=nullptr;mach_msg_type_number_t count=0;
    CHECK(task_threads(mach_task_self(),&threads,&count)==KERN_SUCCESS);
    for(unsigned i=0;i<count;++i)(void)mach_port_deallocate(mach_task_self(),threads[i]);
    CHECK(vm_deallocate(mach_task_self(),reinterpret_cast<vm_address_t>(threads),count*sizeof(thread_act_t))==KERN_SUCCESS);
    return count;
}
void status(dm_status result,dm_error e) {
    if(result!=DM_OK)std::fprintf(stderr,"status=%d domain=%u code=%lld text=%.*s\n",int(result),e.domain,
        static_cast<long long>(e.code),int(e.length),reinterpret_cast<const char*>(e.text));
    CHECK(result==DM_OK);
}
}
int main(int argc,char** argv){
    CHECK(argc==2);
    const auto before_load=thread_count();
    void* image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    if(!image)std::fprintf(stderr,"%s\n",dlerror());
    CHECK(image);
    const auto after_load=thread_count();
    auto bootstrap=reinterpret_cast<Bootstrap>(dlsym(image,"dqd_midi_get_api"));
    CHECK(bootstrap);
    dm_api api{};
    CHECK(bootstrap(2,sizeof api,&api)==DM_INCOMPATIBLE&&api.version==0);
    CHECK(bootstrap(1,168,&api)==DM_INCOMPATIBLE&&api.version==0);
    CHECK(bootstrap(DM_VERSION,168,&api)==DM_INCOMPATIBLE&&api.version==0);
    CHECK(bootstrap(DM_VERSION,sizeof api,&api)==DM_OK&&api.flags==0&&api.initialize_process);
    dm_context* ctx=nullptr;dm_error error{};
    CHECK(api.create(&ctx,&error)==DM_INITIALIZATION_REQUIRED&&!ctx&&error.code==DM_INITIALIZATION_REQUIRED);
    const auto after_preflight=thread_count();
    CHECK(after_load==after_preflight);
    std::printf("Production preflight process threads before/after-load/prerequisite=%u/%u/%u\n",before_load,after_load,after_preflight);
    uint64_t token=0;
    auto missing=api.initialize_process(DM_PREP_BEGIN,&token,&error);
    CHECK(missing==DM_DISPATCH_REQUIRED||missing==DM_OK);
    if(missing==DM_DISPATCH_REQUIRED)CHECK(thread_count()==after_preflight&&token==0);
    std::array<std::thread,8> threads;
    std::array<dm_status,8> results{};
    std::array<dm_error,8> errors{};
    std::array<uint64_t,8> tokens{};
    for(unsigned i=0;i<threads.size();++i)threads[i]=std::thread([&,i]{results[i]=api.initialize_process(DM_PREP_BEGIN_DISPATCH,&tokens[i],&errors[i]);});
    for(auto& thread:threads)thread.join();
    unsigned pending=0;
    for(unsigned i=0;i<results.size();++i){
        if(results[i]==DM_PREPARE_MAIN_PENDING){++pending;token=tokens[i];}
        else CHECK(results[i]==DM_INITIALIZATION_IN_PROGRESS||results[i]==DM_OK);
    }
    if(missing==DM_DISPATCH_REQUIRED){
        CHECK(pending==1&&pthread_main_np());
        CHECK(api.create(&ctx,&error)==DM_INITIALIZATION_REQUIRED&&!ctx);
        status(api.initialize_process(DM_PREP_IS_MAIN,&token,&error),error);
        status(api.initialize_process(DM_PREP_MAIN,&token,&error),error);
        CHECK(api.create(&ctx,&error)==DM_INITIALIZATION_REQUIRED&&!ctx);
        status(api.initialize_process(DM_PREP_COMMIT,&token,&error),error);
    }else CHECK(!pending);
    const auto prepared=thread_count();
    auto create=[&]{
        dm_context* c=nullptr;dm_error e{};auto result=api.create(&c,&e);status(result,e);CHECK(c);
        dm_snapshot snapshot{};dm_endpoint endpoints[DM_MAX_ENDPOINTS]{};
        result=api.snapshot(c,&snapshot,endpoints,DM_MAX_ENDPOINTS,&e);status(result,e);
        if(!snapshot.valid)std::fprintf(stderr,"inventory nonauthoritative: %.*s\n",int(e.length),reinterpret_cast<const char*>(e.text));
        CHECK(snapshot.valid);
        std::printf("production inventory count=%u revision=%llu\n",snapshot.count,static_cast<unsigned long long>(snapshot.revision));
        return c;
    };
    ctx=create();auto* second=create();
    api.shutdown(ctx);api.destroy(ctx);
    api.shutdown(second);api.destroy(second);
    const auto after_last=thread_count();
    const auto t0=clock_gettime_nsec_np(CLOCK_PROCESS_CPUTIME_ID);
    const auto idle_until=std::chrono::steady_clock::now()+std::chrono::milliseconds(500);
    do{
        const auto remaining=std::chrono::duration<double>(idle_until-std::chrono::steady_clock::now()).count();
        if(remaining<=0)break;
        if(CFRunLoopRunInMode(kCFRunLoopDefaultMode,remaining,false)==kCFRunLoopRunFinished)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }while(std::chrono::steady_clock::now()<idle_until);
    const auto t1=clock_gettime_nsec_np(CLOCK_PROCESS_CPUTIME_ID);
    const auto idle=thread_count();
    std::printf("Production isolated process threads prepared/last/idle=%u/%u/%u; process CPU ns in 500ms idle=%llu\n",
        prepared,after_last,idle,static_cast<unsigned long long>(t1-t0));
    // Includes framework threads; anchor fixture independently identifies
    // one owned client/worker and asserts no idle service-source performs.
    CHECK(dlclose(image)==0);
    // Reacquire only an already-loaded image; never call unloaded pointers.
    image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL|RTLD_NOLOAD);CHECK(image);
    bootstrap=reinterpret_cast<Bootstrap>(dlsym(image,"dqd_midi_get_api"));CHECK(bootstrap);
    CHECK(bootstrap(DM_VERSION,sizeof api,&api)==DM_OK&&api.flags==0);
    status(api.initialize_process(DM_PREP_BEGIN,&token,&error),error);ctx=create();api.shutdown(ctx);api.destroy(ctx);
    CHECK(dlclose(image)==0);
    std::printf("Production raw macOS ABI smoke PASS: %u assertions; no traffic tested\n",assertions);
}
