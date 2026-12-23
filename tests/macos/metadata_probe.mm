// Diagnostic independent of DQD.MIDI. Main-thread-only Apple manager/cache
// getters; compare exact refs in a preexisting and fresh process cache before
// and after actual provider updates. Notification callbacks count deliveries
// without touching any CoreMIDI object. No messages sent to other devices.
#include <CoreMIDI/CoreMIDI.h>
#include <Foundation/Foundation.h>
#include <pthread.h>
#include <poll.h>
#include <unistd.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#if __has_include(<CoreMIDI/MIDIUMPEndpointManager.h>)
#import <CoreMIDI/MIDIUMPEndpointManager.h>
#import <CoreMIDI/MIDIUMPEndpoint.h>
#import <CoreMIDI/MIDIUMPFunctionBlock.h>
#define DM_PROBE_METADATA 1
#endif
namespace {
struct Counts {
    std::atomic<unsigned> notice[4]{};
    std::atomic<unsigned> off_main{0};
};
}
int main(){
    if(!pthread_main_np())return 2;
    @autoreleasepool {
#ifdef DM_PROBE_METADATA
        if(@available(macOS 15.0,*)){
            MIDIClientRef client=0;
            if(MIDIClientCreateWithBlock(CFSTR("DQD B3 raw cache observer"),&client,nullptr)||!client)return 2;
            auto* manager=MIDIUMPEndpointManager.sharedInstance;
            if(!manager)return 2;
            // Process-resident test counters: asynchronous notification
            // deliveries need not cease before main returns.
            auto* counts=new Counts;
            NSArray<NSString*>* names=@[MIDIUMPEndpointWasAddedNotification,MIDIUMPEndpointWasRemovedNotification,
                MIDIUMPEndpointWasUpdatedNotification,MIDIUMPFunctionBlockWasUpdatedNotification];
            for(unsigned i=0;i<4;++i){
                if(![[NSNotificationCenter defaultCenter] addObserverForName:names[i] object:nil queue:nil
                    usingBlock:^(NSNotification* note){
                        (void)note;
                        ++counts->notice[i];
                        if(!pthread_main_np())++counts->off_main;
                    }])return 2;
            }
            // Force actual initialization before the parent publishes the
            // producer in the preexisting-cache case.
            std::printf("READY initialEndpoints=%zu\n",size_t(manager.UMPEndpoints.count));std::fflush(stdout);
            for(;;){
                (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.001,false);
                pollfd fd{STDIN_FILENO,POLLIN,0};
                int rc=poll(&fd,1,10);if(rc<0)return 2;if(!rc)continue;
                char command[128]{};
                if(!std::fgets(command,sizeof command,stdin))return 0;
                if(!std::strncmp(command,"quit",4))return 0;
                unsigned source=0,dest=0;
                if(std::sscanf(command,"%u %u",&source,&dest)!=2||!source||!dest)return 2;
                // Bounded actual-main event service after each test action;
                // the probe is not part of production reconciliation.
                for(unsigned i=0;i<12;++i){
                    (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.05,false);
                    usleep(50000);
                }
                @autoreleasepool {
                    bool found=false;
                    for(MIDIUMPEndpoint* endpoint in manager.UMPEndpoints){
                        if(endpoint.MIDISource!=source||endpoint.MIDIDestination!=dest)continue;
                        found=true;auto* blocks=endpoint.functionBlocks;
                        std::printf("raw cache refs=%u/%u blocks=%zu static=%u",source,dest,size_t(blocks.count),unsigned(endpoint.hasStaticFunctionBlocks));
                        for(MIDIUMPFunctionBlock* block in blocks)
                            std::printf("; raw block id=%u direction=%u first=%u span=%u enabled=%u hint=%u MIDI1=%u",
                                unsigned(block.functionBlockID),unsigned(block.direction),unsigned(block.firstGroup),
                                unsigned(block.totalGroupsSpanned),unsigned(block.isEnabled),unsigned(block.UIHint),unsigned(block.MIDI1Info));
                        break;
                    }
                    if(!found)std::printf("RAW_CACHE_ENDPOINT_ABSENT refs=%u/%u",source,dest);
                    // Totals across all notifications delivered to this raw
                    // observer; zero is meaningful, positive counts alone
                    // do not prove association or exact history.
                    std::printf("; notices total add=%u remove=%u endpoint-update=%u block-update=%u off-main=%u\n",
                        counts->notice[0].load(),counts->notice[1].load(),counts->notice[2].load(),
                        counts->notice[3].load(),counts->off_main.load());
                    std::fflush(stdout);
                }
            }
        }
#endif
        std::puts("RAW_CACHE_API_UNAVAILABLE");return 77;
    }
}
