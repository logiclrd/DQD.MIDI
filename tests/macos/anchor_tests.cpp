// Test-only anchor module residency and explicit preparation, native process
// with no other same-process CoreMIDI integration and main thread unpumped.
#include "dqd_midi.h"
#include <dlfcn.h>
#include <pthread.h>
#include <chrono>
#include <thread>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
unsigned assertions=0;
#define CHECK(x) do{++assertions;if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
using Prep=dm_status(*)(dm_error*);
using Identity=dm_status(*)(uint32_t*,uint64_t*,dm_error*);
using Services=unsigned(*)();
}
int main(int argc,char** argv) {
    CHECK(argc==2||argc==3);
    void* image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    CHECK(image);
    auto prep=reinterpret_cast<Prep>(dlsym(image,"b3_prepare"));
    auto identity=reinterpret_cast<Identity>(dlsym(image,"b3_identity"));
    auto services=reinterpret_cast<Services>(dlsym(image,"b3_services"));
    CHECK(prep&&identity&&services);
    dm_error e{};uint32_t client=0;uint64_t worker=0,caller=0;
    (void)pthread_threadid_np(nullptr,&caller);
    CHECK(identity(&client,&worker,&e)==DM_INITIALIZATION_REQUIRED);
    CHECK(!client&&!worker&&!services()&&e.domain==DM_DOMAIN_ABI&&e.code==DM_INITIALIZATION_REQUIRED);
    if(argc==3){
        const bool later_304=std::strcmp(argv[2],"--post-client-304")==0;
        CHECK(later_304||std::strcmp(argv[2],"--partial-failure")==0);
        auto fail=reinterpret_cast<Prep>(dlsym(image,later_304?"b3_prepare_fail_304":"b3_prepare_fail"));CHECK(fail);
        const uint32_t domain=later_304?DM_DOMAIN_OSSTATUS:DM_DOMAIN_ABI;
        const int64_t code=later_304?-304:DM_FAILED;
        e={};CHECK(fail(&e)==DM_FAILED&&e.domain==domain&&e.code==code);
        std::string message(reinterpret_cast<const char*>(e.text),e.length);
        CHECK(message==(later_304?"controlled OSStatus -304 after native anchor client creation":
            "controlled failure after native anchor client creation"));
        e={};CHECK(identity(&client,&worker,&e)==DM_FAILED&&!client&&!worker&&e.domain==domain&&e.code==code);
        e={};CHECK(prep(&e)==DM_FAILED&&e.domain==domain&&e.code==code&&
            std::string(reinterpret_cast<const char*>(e.text),e.length)==message);
        CHECK(dlclose(image)==0);
        image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL|RTLD_NOLOAD);CHECK(image);
        CHECK(dlclose(image)==0);
        std::printf("B3 anchor partial activation controlled %s failure PASS: %u assertions; no retry or false ready\n",
            later_304?"post-client -304":"ABI",assertions);
        return 0;
    }
    std::array<std::thread,8> threads;
    std::array<dm_status,8> results{};
    std::array<dm_error,8> errors{};
    for(unsigned i=0;i<threads.size();++i)threads[i]=std::thread([&,i]{results[i]=prep(&errors[i]);});
    for(auto& t:threads)t.join();
    for(unsigned i=0;i<results.size();++i) {
        if(results[i]!=DM_OK)std::fprintf(stderr,"preparation result=%d domain=%u code=%lld text=%.*s\n",
            int(results[i]),errors[i].domain,static_cast<long long>(errors[i].code),int(errors[i].length),
            reinterpret_cast<const char*>(errors[i].text));
        CHECK(results[i]==DM_OK);
    }
    CHECK(identity(&client,&worker,&e)==DM_OK&&client&&worker&&worker!=caller);
    for(unsigned i=0;i<32;++i) {
        uint32_t c=0;uint64_t t=0;
        CHECK(prep(&e)==DM_OK&&identity(&c,&t,&e)==DM_OK&&client==c&&worker==t);
    }
    // Wait for the last servicing callback to finish, then observe idle
    // source activity (not a proof of universal OS scheduling behavior).
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto before=services();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(services()==before);
    CHECK(dlclose(image)==0);
    // Never call a stale function pointer: reacquire an existing image first.
    image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL|RTLD_NOLOAD);
    CHECK(image);
    prep=reinterpret_cast<Prep>(dlsym(image,"b3_prepare"));
    identity=reinterpret_cast<Identity>(dlsym(image,"b3_identity"));
    CHECK(prep&&identity);
    uint32_t c=0;uint64_t t=0;
    CHECK(prep(&e)==DM_OK&&identity(&c,&t,&e)==DM_OK&&client==c&&worker==t);
    CHECK(dlclose(image)==0);
    std::printf("B3 native anchor fixture PASS: %u assertions client=%u worker=%llu main=%llu idle-source-performs=%u; no logical contexts or native traffic tested\n",
        assertions,client,static_cast<unsigned long long>(worker),static_cast<unsigned long long>(caller),before);
}
