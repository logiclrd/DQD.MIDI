// Diagnostic independent of DQD.MIDI. Main-thread-only Apple's manager/cache
// getters; compare the peer's local configuration with a separate process's
// existing or freshly initialized cache. No messages sent to other devices.
#include <CoreMIDI/CoreMIDI.h>
#include <Foundation/Foundation.h>
#include <pthread.h>
#include <poll.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#if __has_include(<CoreMIDI/MIDIUMPEndpointManager.h>)
#import <CoreMIDI/MIDIUMPEndpointManager.h>
#import <CoreMIDI/MIDIUMPEndpoint.h>
#import <CoreMIDI/MIDIUMPFunctionBlock.h>
#define DM_PROBE_METADATA 1
#endif
int main(){
    if(!pthread_main_np())return 2;
    @autoreleasepool {
#ifdef DM_PROBE_METADATA
        if(@available(macOS 15.0,*)){
            MIDIClientRef client=0;
            if(MIDIClientCreateWithBlock(CFSTR("DQD B3 raw cache observer"),&client,nullptr)||!client)return 2;
            auto* manager=MIDIUMPEndpointManager.sharedInstance;
            if(!manager)return 2;
            // Force actual initialization before the parent publishes the
            // producer in the preexisting-cache case.
            std::printf("READY initialEndpoints=%zu\n",size_t(manager.UMPEndpoints.count));std::fflush(stdout);
            pollfd fd{STDIN_FILENO,POLLIN,0};
            bool ready=false;
            for(unsigned attempt=0;attempt<1000;++attempt){
                (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.001,false);
                int rc=poll(&fd,1,10);if(rc<0)return 2;
                if(rc){ready=true;break;}
            }
            if(!ready)return 2;
            unsigned source=0,dest=0;
            if(std::scanf("%u %u",&source,&dest)!=2||!source||!dest)return 2;
            bool found=false;
            // Repeated main-loop observation for diagnostic purposes only.
            for(unsigned attempt=0;attempt<24;++attempt){
                @autoreleasepool {
                    (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.05,false);
                    for(MIDIUMPEndpoint* endpoint in manager.UMPEndpoints){
                        if(endpoint.MIDISource!=source||endpoint.MIDIDestination!=dest)continue;
                        const bool report=!found||attempt>=8;
                        found=true;
                        if(!report)break;
                        auto* blocks=endpoint.functionBlocks;
                        std::printf("raw cache refs=%u/%u blocks=%zu static=%u\n",source,dest,size_t(blocks.count),unsigned(endpoint.hasStaticFunctionBlocks));
                        for(MIDIUMPFunctionBlock* block in blocks)
                            std::printf("raw block id=%u direction=%u first=%u span=%u enabled=%u hint=%u MIDI1=%u\n",
                                unsigned(block.functionBlockID),unsigned(block.direction),unsigned(block.firstGroup),
                                unsigned(block.totalGroupsSpanned),unsigned(block.isEnabled),unsigned(block.UIHint),unsigned(block.MIDI1Info));
                        break;
                    }
                }
                // Snapshot twice: once shortly after publication, then after
                // servicing the native loop. Do not equate mere ref presence
                // to qualified group direction.
                if(found&&attempt>=8)break;
                usleep(50000);
            }
            if(!found){std::puts("RAW_CACHE_ENDPOINT_ABSENT");return 77;}
            std::puts("RAW_CACHE_OBSERVATION_COMPLETE (not a directional qualification)");return 0;
        }
#endif
        std::puts("RAW_CACHE_API_UNAVAILABLE");return 77;
    }
}
