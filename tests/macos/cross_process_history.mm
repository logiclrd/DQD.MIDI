// Native-only characterization: independent process fixture, one first
// anchor client, no production reconciliation, no metadata manager.
#include "anchor.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <sstream>
#include <pthread.h>

using namespace dm_macos;
using namespace std::chrono_literals;
namespace {
struct Record {unsigned kind,object,type,parent;uint64_t thread;};
struct Trace {
    std::mutex mutex;
    std::condition_variable cv;
    std::array<Record,1024> data{};
    size_t count=0;
    bool lost=false;
};
Trace* const trace=new Trace;
void notify(const MIDINotification* n) noexcept {
    std::lock_guard lock(trace->mutex);
    if(!n||n->messageSize<sizeof(MIDINotification)||trace->count==trace->data.size())trace->lost=true;
    else {
        Record r{};r.kind=unsigned(n->messageID);(void)pthread_threadid_np(nullptr,&r.thread);
        if(n->messageID==kMIDIMsgObjectAdded||n->messageID==kMIDIMsgObjectRemoved){
            if(n->messageSize<sizeof(MIDIObjectAddRemoveNotification))trace->lost=true;
            else {
                auto* a=reinterpret_cast<const MIDIObjectAddRemoveNotification*>(n);
                r.object=a->child;r.type=unsigned(a->childType);r.parent=a->parent;
            }
        }
        else if(n->messageID==kMIDIMsgPropertyChanged){
            if(n->messageSize<sizeof(MIDIObjectPropertyChangeNotification))trace->lost=true;
            else {
                auto* a=reinterpret_cast<const MIDIObjectPropertyChangeNotification*>(n);
                r.object=a->object;r.type=unsigned(a->objectType);
            }
        }
        trace->data[trace->count++]=r;
    }
    trace->cv.notify_all();
}
bool listed(MIDIEndpointRef ref,bool input) {
    auto count=input?MIDIGetNumberOfSources():MIDIGetNumberOfDestinations();
    for(ItemCount i=0;i<count;++i)if((input?MIDIGetSource(i):MIDIGetDestination(i))==ref)return true;
    return false;
}
}
// Link the anchor implementation into a test-only dylib, whose address is
// used for the residency pin rather than dlopening an executable.
extern "C" DM_EXPORT int cross_process_history(const void* image) {
    dm_error e{};
    if(prepare_process({notify,nullptr,nullptr},image,&e)!=DM_OK){
        std::cout<<"ERROR phase=initial-preparation operation=prepare_process domain="
            <<(e.domain==DM_DOMAIN_OSSTATUS?"OSStatus":"non-OSStatus")
            <<" domain_id="<<e.domain<<" code="<<e.code<<" diagnostic="
            <<std::string(reinterpret_cast<const char*>(e.text),e.length)<<std::endl;
        return 1;
    }
    Anchor* anchor=nullptr;
    if(require_process(&anchor,&e)!=DM_OK)return 1;
    std::cout<<"READY"<<std::endl;
    std::string line;
    while(std::getline(std::cin,line)){
        std::istringstream command(line);
        unsigned kind=0;MIDIEndpointRef source=0,dest=0;
        command>>kind>>source>>dest;
        if(!kind)break;
        bool s=false,d=false;
        {
            std::unique_lock lock(trace->mutex);
            trace->cv.wait_for(lock,5s,[&]{
                s=d=false;
                for(size_t i=0;i<trace->count;++i){
                    auto r=trace->data[i];
                    if(r.kind==kind){s|=r.object==source;d|=r.object==dest;}
                }
                return trace->lost||(s&&d);
            });
            for(size_t i=0;i<trace->count;++i){
                auto r=trace->data[i];
                std::cout<<"TRACE kind="<<r.kind<<" object="<<r.object<<" type="<<r.type<<" parent="<<r.parent<<" thread="<<r.thread<<std::endl;
            }
            std::cout<<"NOTICES source="<<s<<" destination="<<d<<" lost="<<trace->lost<<std::endl;
            if(trace->lost)return 1;
        }
        bool sl=false,dl=false;
        auto query=[&]() noexcept {
            sl=listed(source,true);dl=listed(dest,false);
            for(bool input:{true,false}){
                auto count=input?MIDIGetNumberOfSources():MIDIGetNumberOfDestinations();
                for(ItemCount i=0;i<count;++i){
                    auto ref=input?MIDIGetSource(i):MIDIGetDestination(i);SInt32 uid=0;
                    auto rc=MIDIObjectGetIntegerProperty(ref,kMIDIPropertyUniqueID,&uid);
                    MIDIEntityRef entity=0;auto parent=MIDIEndpointGetEntity(ref,&entity);
                    std::cout<<"SNAP ref="<<ref<<" uid="<<uid<<" rc="<<rc<<" input="<<input<<" entity="<<entity<<" entityStatus="<<parent<<std::endl;
                }
            }
        };
        if(!anchor->invoke(query))return 1;
        std::cout<<"RESULT "<<s<<" "<<d<<" "<<sl<<" "<<dl<<std::endl;
    }
    return 0;
}
