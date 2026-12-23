// Independent disposable process; never loads DQD.MIDI or touches endpoints.
// Replicate initial block-client creation on an owner thread with a run loop.
#include "../../native/macos/client_start.hpp"
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>
#include <Foundation/Foundation.h>
#include <chrono>
#include <cstdlib>
#include <future>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>

using namespace dm_macos::client_start;
namespace {
void perform(void*) {}
void owner(std::promise<Result>& outcome) {
    @autoreleasepool {
        auto loop=CFRunLoopGetCurrent();
        CFRunLoopSourceContext context{};
        context.perform=perform;
        auto source=CFRunLoopSourceCreate(nullptr,0,&context);
        if(!source) {
            std::cout<<"ERROR operation=CFRunLoopSourceCreate diagnostic=no-source\n"<<std::flush;
            outcome.set_value(Result::InvalidClient);
            return;
        }
        CFRunLoopAddSource(loop,source,kCFRunLoopDefaultMode);
        std::cout<<"ARMED pid="<<getpid()<<std::endl;
        std::string command;
        if(!std::getline(std::cin,command)||command!="go"){
            outcome.set_value(Result::InvalidClient);
            return;
        }
        const auto start=std::chrono::steady_clock::now();
        auto outcome_value=run([&](std::size_t i,int delay){
            MIDIClientRef client=0;
            const auto status=MIDIClientCreateWithBlock(CFSTR("DQD B3 disposable client-start probe"),&client,
                ^(const MIDINotification*){});
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now()-start).count();
            std::cout<<"ATTEMPT pid="<<getpid()<<" index="<<i<<" wait_ms="<<delay<<" elapsed_ms="<<elapsed
                <<" operation=MIDIClientCreateWithBlock domain=OSStatus code="<<status<<" client="<<client
                <<" diagnostic=\"initial block-client creation\""<<std::endl;
            return Attempt{status,client};
        },[](int delay){std::this_thread::sleep_for(std::chrono::milliseconds(delay));});
        const auto result=outcome_value.result;
        outcome.set_value(result);
        if(result==Result::FirstSuccess||result==Result::InlineRecovered)
            CFRunLoopRun();
        // No disposal or reconnect after successful activation. Process exit
        // is the only teardown, including ambiguous partial native activation.
    }
}
}
int main() {
    std::promise<Result> outcome;
    auto result=outcome.get_future();
    std::thread worker(owner,std::ref(outcome));
    worker.detach();
    const auto value=result.get();
    std::cout<<"RESULT "<<name(value)<<std::endl;
    if(value==Result::FirstSuccess||value==Result::InlineRecovered) {
        std::string command;
        if(!std::getline(std::cin,command)||command!="quit")std::_Exit(2);
        std::_Exit(0);
    }
    std::_Exit(value==Result::Exhausted?78:1);
}
