// Actual production native ABI; fresh process, no same-process CoreMIDI peer.
#include "dqd_midi.h"
#include <dlfcn.h>
#include <array>
#include <thread>
#include <cstdio>
#include <cstdlib>

namespace {
unsigned assertions=0;
#define CHECK(x) do{++assertions;if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
using Bootstrap=dm_status(*)(uint32_t,uint32_t,dm_api*);
void status(dm_status result,dm_error e) {
    if(result!=DM_OK)std::fprintf(stderr,"status=%d domain=%u code=%lld text=%.*s\n",int(result),e.domain,
        static_cast<long long>(e.code),int(e.length),reinterpret_cast<const char*>(e.text));
    CHECK(result==DM_OK);
}
}
int main(int argc,char** argv){
    CHECK(argc==2);
    void* image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    if(!image)std::fprintf(stderr,"%s\n",dlerror());
    CHECK(image);
    auto bootstrap=reinterpret_cast<Bootstrap>(dlsym(image,"dqd_midi_get_api"));
    CHECK(bootstrap);
    dm_api api{};
    CHECK(bootstrap(1,168,&api)==DM_INCOMPATIBLE&&api.version==0);
    CHECK(bootstrap(DM_VERSION,168,&api)==DM_INCOMPATIBLE&&api.version==0);
    CHECK(bootstrap(DM_VERSION,sizeof api,&api)==DM_OK&&api.flags==0&&api.initialize_process);
    dm_context* ctx=nullptr;dm_error error{};
    CHECK(api.create(&ctx,&error)==DM_INITIALIZATION_REQUIRED&&!ctx&&error.code==DM_INITIALIZATION_REQUIRED);
    std::array<std::thread,8> threads;
    std::array<dm_status,8> results{};
    std::array<dm_error,8> errors{};
    for(unsigned i=0;i<threads.size();++i)threads[i]=std::thread([&,i]{results[i]=api.initialize_process(&errors[i]);});
    for(auto& thread:threads)thread.join();
    for(unsigned i=0;i<results.size();++i)status(results[i],errors[i]);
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
    CHECK(dlclose(image)==0);
    // Reacquire only an already-loaded image; never call unloaded pointers.
    image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL|RTLD_NOLOAD);CHECK(image);
    bootstrap=reinterpret_cast<Bootstrap>(dlsym(image,"dqd_midi_get_api"));CHECK(bootstrap);
    CHECK(bootstrap(DM_VERSION,sizeof api,&api)==DM_OK&&api.flags==0);
    status(api.initialize_process(&error),error);ctx=create();api.shutdown(ctx);api.destroy(ctx);
    CHECK(dlclose(image)==0);
    std::printf("Production raw macOS ABI smoke PASS: %u assertions; no traffic tested\n",assertions);
}
