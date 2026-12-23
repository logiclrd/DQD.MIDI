// Test-only independent CoreMIDI process. Own virtual endpoints only; never
// resolve an output by label, use physical hardware, or share product process.
#include <CoreMIDI/CoreMIDI.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Foundation/Foundation.h>
#if __has_include(<CoreMIDI/MIDIUMPMutableEndpoint.h>)
#import <CoreMIDI/MIDIUMPMutableEndpoint.h>
#import <CoreMIDI/MIDIUMPMutableFunctionBlock.h>
#define DM_PEER_METADATA 1
#endif
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <sstream>
#include <vector>

namespace {
struct Record {unsigned sink;uint32_t word;};
struct Trace {
    std::mutex mutex;
    std::array<Record,16384> data{};
    size_t count=0;
    bool overflow=false;
    void receive(unsigned sink,const MIDIEventList* list) noexcept {
        std::lock_guard lock(mutex);
        if(!list||list->protocol!=kMIDIProtocol_1_0){overflow=true;return;}
        auto* packet=&list->packet[0];
        for(UInt32 i=0;i<list->numPackets;++i){
            for(UInt32 j=0;j<packet->wordCount;++j){
                if(count==data.size()){overflow=true;return;}
                data[count++]={sink,packet->words[j]};
            }
            if(i+1<list->numPackets)packet=MIDIEventPacketNext(packet);
        }
    }
    void drain() {
        std::lock_guard lock(mutex);
        if(overflow)std::cout<<"ERR trace-overflow"<<std::endl;
        else {
            std::cout<<"OK "<<count;
            for(size_t i=0;i<count;++i)std::cout<<" "<<data[i].sink<<" "<<std::hex<<data[i].word<<std::dec;
            std::cout<<std::endl;
        }
        count=0;overflow=false;
    }
};
// Life extends through process exit independently of native block disposal.
Trace* const trace=new Trace;
struct Pair {MIDIEndpointRef source=0,dest=0;SInt32 source_uid=0,dest_uid=0;};
bool check(OSStatus rc,const char* stage) {
    if(!rc)return true;
    std::cout<<"ERR "<<stage<<" "<<rc<<std::endl;
    return false;
}
bool add(MIDIClientRef client,Pair& pair,unsigned idx,bool restore) {
    if(pair.source||pair.dest){std::cout<<"ERR already-present"<<std::endl;return false;}
    if(!check(MIDISourceCreateWithProtocol(client,CFSTR("DQD.B3 雪 duplicate"),kMIDIProtocol_1_0,&pair.source),"source-create"))return false;
    if(!check(MIDIDestinationCreateWithProtocol(client,CFSTR("DQD.B3 雪 duplicate"),kMIDIProtocol_1_0,&pair.dest,
        ^(const MIDIEventList* list,void*){trace->receive(idx,list);}),"destination-create"))return false;
    if(restore){
        if(!check(MIDIObjectSetIntegerProperty(pair.source,kMIDIPropertyUniqueID,pair.source_uid),"source-uid-restore")||
           !check(MIDIObjectSetIntegerProperty(pair.dest,kMIDIPropertyUniqueID,pair.dest_uid),"dest-uid-restore"))return false;
    }
    if(!check(MIDIObjectGetIntegerProperty(pair.source,kMIDIPropertyUniqueID,&pair.source_uid),"source-uid")||
       !check(MIDIObjectGetIntegerProperty(pair.dest,kMIDIPropertyUniqueID,&pair.dest_uid),"dest-uid"))return false;
    std::cout<<"OK "<<pair.source<<" "<<pair.dest<<" "<<pair.source_uid<<" "<<pair.dest_uid<<std::endl;return true;
}
bool drop(Pair& pair) {
    if(!pair.source||!pair.dest){std::cout<<"ERR not-present"<<std::endl;return false;}
    if(!check(MIDIEndpointDispose(pair.source),"dispose-source")||
       !check(MIDIEndpointDispose(pair.dest),"dispose-destination"))return false;
    pair.source=pair.dest=0;std::cout<<"OK"<<std::endl;return true;
}
bool emit(MIDIEndpointRef source,const std::vector<uint32_t>& words) {
    if(!source||words.empty()||words.size()>32){std::cout<<"ERR invalid-stimulus"<<std::endl;return false;}
    alignas(MIDIEventList) unsigned char storage[sizeof(MIDIEventList)]{};
    auto* list=reinterpret_cast<MIDIEventList*>(storage);
    auto* tail=MIDIEventListInit(list,kMIDIProtocol_1_0);
    if(!MIDIEventListAdd(list,sizeof storage,tail,0,words.size(),words.data())){
        std::cout<<"ERR build-event-list"<<std::endl;return false;
    }
    return check(MIDIReceivedEventList(source,list),"emit");
}
}
int main(){
    if(!pthread_main_np())return 2;
    @autoreleasepool {
        MIDIClientRef client=0;
        if(auto rc=MIDIClientCreateWithBlock(CFSTR("DQD B3 independent fixture"),&client,nullptr)){
            std::cout<<"ERR phase=initial-client operation=MIDIClientCreateWithBlock domain=OSStatus code="
                <<rc<<" diagnostic=independent fixture initial client creation"<<std::endl;
            return 1;
        }
        std::array<Pair,4> pairs{};
#ifdef DM_PEER_METADATA
        // ARC owns these test-only mutable objects; actions always on main.
        id meta=nil;
        id inputBlock=nil;
        id outputBlock=nil;
#endif
        std::cout<<"READY"<<std::endl;
        for(;;){
            // Test-control IPC; the fixture and consumer each serve their own actual main loop.
            (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.001,false);
            pollfd fd{STDIN_FILENO,POLLIN,0};
            auto rc=poll(&fd,1,20);
            if(rc<0)return 1;
            if(!rc)continue;
            std::string line;
            if(!std::getline(std::cin,line))break;
            @autoreleasepool {
                std::istringstream command(line);std::string op;command>>op;
                if(op=="quit")break;
                if(op=="recv"){trace->drain();continue;}
#ifdef DM_PEER_METADATA
                if(op=="metadata"||op=="metadata-static"){
                    if(!pthread_main_np())return 2;
                    if(@available(macOS 15.0,*)){
                        const bool static_config=op=="metadata-static";
                        const unsigned expected_blocks=static_config?1:2;
                        MIDI2DeviceManufacturer manufacturer{};
                        // SDK MIDIUMPCI.h: one-byte IDs have trailing zeroes.
                        // 0x7d is the non-commercial SysEx manufacturer ID.
                        manufacturer.sysExIDByte[0]=0x7d;
                        MIDI2DeviceRevisionLevel revision{};
                        MIDI2DeviceInfo* info=[[MIDI2DeviceInfo alloc] initWithManufacturerID:manufacturer family:1 modelNumber:1 revisionLevel:revision];
                        if(!info){std::cout<<"UNAVAILABLE MIDI2DeviceInfo initializer returned nil"<<std::endl;continue;}
                        meta=[[MIDIUMPMutableEndpoint alloc] initWithName:@"DQD.B3 metadata" deviceInfo:info
                            productInstanceID:@"DQD-B3-T3" MIDIProtocol:kMIDIProtocol_2_0 destinationCallback:^(const MIDIEventList* list,void*){trace->receive(3,list);}];
                        if(!meta){std::cout<<"UNAVAILABLE MIDIUMPMutableEndpoint initializer returned nil"<<std::endl;continue;}
                        inputBlock=[[MIDIUMPMutableFunctionBlock alloc] initWithName:static_config?@"Remote bidirectional":@"Remote input"
                            direction:static_config?kMIDIUMPFunctionBlockDirectionBidirectional:kMIDIUMPFunctionBlockDirectionInput
                            firstGroup:3 totalGroupsSpanned:1 maxSysEx8Streams:0 MIDI1Info:MIDIUMPFunctionBlockMIDI1Info(0)
                            UIHint:static_config?kMIDIUMPFunctionBlockUIHintUnknown:kMIDIUMPFunctionBlockUIHintReceiver isEnabled:YES];
                        outputBlock=static_config?nil:[[MIDIUMPMutableFunctionBlock alloc] initWithName:@"Remote output" direction:kMIDIUMPFunctionBlockDirectionOutput
                            firstGroup:5 totalGroupsSpanned:1 maxSysEx8Streams:0 MIDI1Info:MIDIUMPFunctionBlockMIDI1Info(0) UIHint:kMIDIUMPFunctionBlockUIHintSender isEnabled:YES];
                        NSError* error=nil;
                        MIDIUMPMutableEndpoint* endpoint=meta;
                        if(!inputBlock||(!static_config&&!outputBlock)){std::cout<<"UNAVAILABLE FunctionBlock initializer returned nil (input="<<bool(inputBlock)<<", output="<<bool(outputBlock)<<")"<<std::endl;continue;}
                        std::cerr<<"metadata static="<<static_config<<" protocol=2 main="<<pthread_main_np()<<" initial enabled="<<bool(endpoint.isEnabled)
                            <<" blocks="<<endpoint.mutableFunctionBlocks.count<<" refs="<<endpoint.MIDISource<<"/"<<endpoint.MIDIDestination<<std::endl;
                        if(endpoint.isEnabled&&![endpoint setEnabled:NO error:&error]){
                            std::cout<<"UNAVAILABLE disable before registration "<<(error.localizedDescription.UTF8String?:"no NSError")<<std::endl;continue;
                        }
                        error=nil;
                        NSArray<MIDIUMPMutableFunctionBlock*>* configuration=static_config?@[inputBlock]:@[inputBlock,outputBlock];
                        if(![endpoint registerFunctionBlocks:configuration markAsStatic:static_config error:&error]){
                            std::cerr<<"registerFunctionBlocks returned NO: "<<(error.localizedDescription.UTF8String?:"no NSError")
                                <<"; enabled="<<bool(endpoint.isEnabled)<<" blocks="<<endpoint.mutableFunctionBlocks.count<<std::endl;
                            // Public writable property is an alternative configuration
                            // candidate, not evidence of registration or discovery.
                            if(!endpoint.isEnabled&&endpoint.mutableFunctionBlocks.count!=expected_blocks){
                                endpoint.mutableFunctionBlocks=configuration;
                                std::cerr<<"mutableFunctionBlocks setter count="<<endpoint.mutableFunctionBlocks.count<<std::endl;
                            }
                            if(endpoint.mutableFunctionBlocks.count!=expected_blocks){
                                std::cout<<"UNAVAILABLE registerFunctionBlocks and property configuration failed"<<std::endl;continue;
                            }
                        }
                        error=nil;
                        if(!endpoint.isEnabled&&![endpoint setEnabled:YES error:&error]&&!endpoint.isEnabled){
                            std::cout<<"UNAVAILABLE setEnabled "<<(error.localizedDescription.UTF8String?:"no NSError")<<std::endl;continue;
                        }
                        std::cerr<<"metadata enable: enabled="<<bool(endpoint.isEnabled)<<" blocks="<<endpoint.functionBlocks.count
                            <<" mutable="<<endpoint.mutableFunctionBlocks.count<<std::endl;
                        if(!endpoint.isEnabled||endpoint.functionBlocks.count!=expected_blocks||!endpoint.MIDISource||!endpoint.MIDIDestination){
                            std::cout<<"UNAVAILABLE enabled endpoint did not expose expected blocks and exact refs"<<std::endl;continue;
                        }
                        for(MIDIUMPFunctionBlock* block in endpoint.functionBlocks)
                            std::cerr<<"fixture block id="<<unsigned(block.functionBlockID)<<" direction="<<unsigned(block.direction)
                                <<" first="<<unsigned(block.firstGroup)<<" span="<<unsigned(block.totalGroupsSpanned)
                                <<" enabled="<<bool(block.isEnabled)<<" MIDI1="<<unsigned(block.MIDI1Info)<<std::endl;
                        std::cout<<"OK "<<endpoint.MIDISource<<" "<<endpoint.MIDIDestination<<std::endl;
                    }else std::cout<<"UNAVAILABLE metadata API unavailable"<<std::endl;
                    continue;
                }
                if(op=="configure-meta-away"||op=="configure-meta"){
                    if(!pthread_main_np())return 2;
                    if(@available(macOS 15.0,*)){
                        // Investigate whether a real post-registration update repairs a
                        // cache direction published as SDK Unknown despite local input/output.
                        const bool away=op=="configure-meta-away";
                        auto reconfigure=[](MIDIUMPMutableFunctionBlock* block,MIDIUMPGroupNumber group,
                            MIDIUMPFunctionBlockDirection dir,MIDIUMPFunctionBlockUIHint hint){
                            NSError* error=nil;
                            bool ok=[block reconfigureWithFirstGroup:group direction:dir MIDI1Info:MIDIUMPFunctionBlockMIDI1Info(0) UIHint:hint error:&error];
                            std::cerr<<"metadata reconfigure returned="<<ok<<" error="<<(error.localizedDescription.UTF8String?:"no NSError")
                                <<" id="<<unsigned(block.functionBlockID)<<" direction="<<unsigned(block.direction)
                                <<" first="<<unsigned(block.firstGroup)<<" span="<<unsigned(block.totalGroupsSpanned)<<std::endl;
                            return block.direction==dir&&block.firstGroup==group&&block.totalGroupsSpanned==1;
                        };
                        bool a=reconfigure(inputBlock,away?4:3,kMIDIUMPFunctionBlockDirectionInput,kMIDIUMPFunctionBlockUIHintReceiver);
                        bool b=reconfigure(outputBlock,away?6:5,kMIDIUMPFunctionBlockDirectionOutput,kMIDIUMPFunctionBlockUIHintSender);
                        std::cout<<(a&&b?"OK":"ERR mutable function block reconfiguration")<<std::endl;
                    }else std::cout<<"ERR metadata unavailable"<<std::endl;
                    continue;
                }
                if(op=="restore-meta-endpoint"){
                    if(!pthread_main_np())return 2;
                    if(@available(macOS 15.0,*)){
                        NSError* error=nil;MIDIUMPMutableEndpoint* endpoint=meta;
                        bool ok=[endpoint setEnabled:YES error:&error];
                        std::cerr<<"metadata endpoint restore returned="<<ok<<" error="<<(error.localizedDescription.UTF8String?:"no NSError")
                            <<" enabled="<<bool(endpoint.isEnabled)<<" refs="<<endpoint.MIDISource<<"/"<<endpoint.MIDIDestination<<std::endl;
                        if(endpoint.isEnabled&&endpoint.MIDISource&&endpoint.MIDIDestination)
                            std::cout<<"OK "<<endpoint.MIDISource<<" "<<endpoint.MIDIDestination<<std::endl;
                        else std::cout<<"ERR metadata endpoint restore"<<std::endl;
                    }else std::cout<<"ERR metadata unavailable"<<std::endl;
                    continue;
                }
                if(op=="disable-meta"||op=="enable-meta"||op=="drop-meta"){
                    if(!pthread_main_np())return 2;
                    if(@available(macOS 15.0,*)){
                        NSError* error=nil;
                        MIDIUMPMutableEndpoint* endpoint=meta;
                        MIDIUMPMutableFunctionBlock* block=inputBlock;
                        const bool ok=op=="drop-meta"?[endpoint setEnabled:NO error:&error]:
                            [block setEnabled:op=="enable-meta" error:&error];
                        bool desired=op=="enable-meta";
                        bool actual=op=="drop-meta"?endpoint.isEnabled:block.isEnabled;
                        std::cerr<<"metadata change "<<op<<" returned="<<ok<<" actual="<<actual<<" desired="<<desired<<std::endl;
                        if(ok||actual==desired)std::cout<<"OK"<<std::endl;
                        else std::cout<<"ERR metadata change "<<(error.localizedDescription.UTF8String?:"failed")<<std::endl;
                    }else std::cout<<"ERR metadata unavailable"<<std::endl;
                    continue;
                }
#endif
                unsigned idx=0;command>>idx;
                if(idx>=pairs.size()){std::cout<<"ERR index"<<std::endl;continue;}
                auto& pair=pairs[idx];
                if(op=="add"){(void)add(client,pair,idx,false);continue;}
                if(op=="restore"){(void)add(client,pair,idx,true);continue;}
                if(op=="drop"){(void)drop(pair);continue;}
                if(op=="rename"){
                    if(check(MIDIObjectSetStringProperty(pair.source,kMIDIPropertyName,CFSTR("DQD.B3 更新")),"rename"))std::cout<<"OK"<<std::endl;
                    continue;
                }
                if(op=="offline"||op=="online"){
                    if(check(MIDIObjectSetIntegerProperty(pair.source,kMIDIPropertyOffline,op=="offline"?1:0),"offline"))std::cout<<"OK"<<std::endl;
                    continue;
                }
                if(op=="emit"||op=="burst"){
                    unsigned repeat=1;if(op=="burst")command>>repeat;
                    std::vector<uint32_t> words;uint32_t value=0;
                    while(command>>std::hex>>value)words.push_back(value);
                    bool ok=repeat<=4096;
                    for(unsigned i=0;i<repeat&&ok;++i)ok=emit(pair.source,words);
                    if(ok)std::cout<<"OK"<<std::endl;
                    continue;
                }
                std::cout<<"ERR command"<<std::endl;
            }
        }
#ifdef DM_PEER_METADATA
        if(@available(macOS 15.0,*)){
            if(meta){NSError* error=nil;MIDIUMPMutableEndpoint* endpoint=meta;(void)[endpoint setEnabled:NO error:&error];}
        }
#endif
        for(auto& pair:pairs){
            if(pair.source&&!check(MIDIEndpointDispose(pair.source),"final-source-dispose"))return 1;
            if(pair.dest&&!check(MIDIEndpointDispose(pair.dest),"final-dest-dispose"))return 1;
        }
        // No last-client disposal/recreation experiment. Process exit.
        return 0;
    }
}
