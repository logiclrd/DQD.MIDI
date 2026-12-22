// B3 prerequisite experiment, not the production backend or public-API qualification.
// Each invocation owns its virtual source/destination and exits with the clients alive.
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>
#include <pthread.h>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

using namespace std::chrono_literals;
namespace {
uint64_t thread_id() noexcept {
    uint64_t id=0;
    (void)pthread_threadid_np(nullptr,&id);
    return id;
}
struct Record {
    MIDIObjectRef object{};
    MIDIObjectType type{};
    MIDINotificationMessageID kind{};
    uint64_t thread{};
};
struct Trace {
    std::mutex mutex;
    std::condition_variable cv;
    std::array<Record,4096> records{};
    size_t count=0;
    bool lost=false;
    void notify(const MIDINotification* n) noexcept {
        std::lock_guard lock(mutex);
        if(!n || n->messageSize<sizeof(MIDINotification))lost=true;
        else if(n->messageID==kMIDIMsgObjectAdded || n->messageID==kMIDIMsgObjectRemoved) {
            if(n->messageSize<sizeof(MIDIObjectAddRemoveNotification) || count==records.size())lost=true;
            else {
                const auto* a=reinterpret_cast<const MIDIObjectAddRemoveNotification*>(n);
                records[count++]={a->child,a->childType,n->messageID,thread_id()};
            }
        }
        cv.notify_all();
    }
    bool wait(MIDIObjectRef source,MIDIObjectRef destination,MIDINotificationMessageID kind) {
        std::unique_lock lock(mutex);
        auto received=[&]{
            bool s=false,d=false;
            for(size_t i=0;i<count;++i) {
                const auto& r=records[i];
                if(r.kind!=kind)continue;
                s |= r.object==source;
                d |= r.object==destination;
            }
            return s&&d;
        };
        cv.wait_for(lock,5s,[&]{return lost||received();});
        std::printf("NOTICE kind=%u exact-source=%u exact-destination=%u received=%d lost=%d count=%zu\n",
            unsigned(kind),unsigned(source),unsigned(destination),int(received()),int(lost),count);
        for(size_t i=0;i<count;++i) {
            const auto r=records[i];
            if(r.kind==kind && (r.object==source || r.object==destination))
                std::printf("  object=%u type=%d callback-thread=%llu\n",
                    unsigned(r.object),int(r.type),static_cast<unsigned long long>(r.thread));
        }
        return !lost&&received();
    }
};
// Keep the run loop live with a source, not periodic enumeration or polling.
// The external owner can intentionally wait without ever servicing its loop.
struct Owner {
    std::shared_ptr<Trace> trace=std::make_shared<Trace>();
    std::mutex mutex;
    std::condition_variable cv;
    CFRunLoopRef loop=nullptr;
    CFRunLoopSourceRef source=nullptr;
    MIDIClientRef client=0;
    OSStatus status=0;
    bool initialized=false, service=false, entered=false, stopping=false;
    uint64_t tid=0;
    std::thread worker;
    static void perform(void* ref) noexcept {
        auto& o=*static_cast<Owner*>(ref);
        std::lock_guard lock(o.mutex);
        o.entered=true;
        o.cv.notify_all();
        if(o.stopping)CFRunLoopStop(o.loop);
    }
    void start(bool serviced,CFStringRef name) {
        worker=std::thread([this,serviced,name]{
            auto capture=trace;
            tid=thread_id();
            loop=CFRunLoopGetCurrent();
            CFRetain(loop);
            CFRunLoopSourceContext context{};
            context.info=this;
            context.perform=perform;
            source=CFRunLoopSourceCreate(nullptr,0,&context);
            if(source) {
                CFRunLoopAddSource(loop,source,kCFRunLoopDefaultMode);
                status=MIDIClientCreateWithBlock(name,&client,^(const MIDINotification* n){
                    capture->notify(n);
                });
            }
            {
                std::unique_lock lock(mutex);
                service=serviced;
                initialized=true;
                cv.notify_all();
                cv.wait(lock,[&]{return service||stopping;});
                if(source && !stopping) {
                    CFRunLoopSourceSignal(source);
                    lock.unlock();
                    CFRunLoopRun();
                }
            }
            if(source) {
                CFRunLoopRemoveSource(loop,source,kCFRunLoopDefaultMode);
            }
        });
        std::unique_lock lock(mutex);
        cv.wait(lock,[&]{return initialized;});
        if(serviced && source)cv.wait(lock,[&]{return entered;});
        std::printf("OWNER client=%u status=%d source=%d serviced=%d entered=%d thread=%llu\n",
            unsigned(client),int(status),int(source!=nullptr),int(serviced),int(entered),
            static_cast<unsigned long long>(tid));
    }
    bool available() const {return source && !status && client;}
    void begin_service() {
        std::unique_lock lock(mutex);
        service=true;
        cv.notify_all();
        cv.wait(lock,[&]{return entered;});
    }
    ~Owner() {
        if(!worker.joinable())return;
        {
            std::lock_guard lock(mutex);
            stopping=true;
            if(source && entered) {
                CFRunLoopSourceSignal(source);
                CFRunLoopWakeUp(loop);
            }
            cv.notify_all();
        }
        worker.join();
        if(source)CFRelease(source);
        if(loop)CFRelease(loop);
        // No last-client dispose experiment; process exit releases clients.
    }
};
bool check_status(const char* op,OSStatus rc) {
    std::printf("NATIVE %s status=%d\n",op,int(rc));
    return rc==0;
}
bool listed(MIDIEndpointRef ref,bool input) {
    const auto count=input?MIDIGetNumberOfSources():MIDIGetNumberOfDestinations();
    for(ItemCount i=0;i<count;++i)
        if((input?MIDIGetSource(i):MIDIGetDestination(i))==ref)return true;
    return false;
}
}
int main(int argc,char** argv) {
    std::setvbuf(stdout,nullptr,_IONBF,0);
    if(argc!=2)return 64;
    const bool first=std::strcmp(argv[1],"library-first")==0;
    const bool serviced=std::strcmp(argv[1],"external-serviced")==0;
    const bool paused=std::strcmp(argv[1],"external-unserviced")==0;
    if(!first&&!serviced&&!paused)return 64;
    std::printf("SCENARIO %s main-unpumped thread=%llu\n",argv[1],
        static_cast<unsigned long long>(thread_id()));
    Owner external,anchor;
    if(!first) {
        external.start(serviced,CFSTR("DQD B3 gate external"));
        if(!external.available())return 77;
    }
    anchor.start(true,CFSTR("DQD B3 gate anchor"));
    if(!anchor.available())return 77;
    MIDIClientRef peer=0;
    if(!check_status("peer client",MIDIClientCreateWithBlock(CFSTR("DQD B3 gate peer"),&peer,nullptr)))return 77;
    MIDIEndpointRef source=0,destination=0;
    if(!check_status("source create",MIDISourceCreateWithProtocol(peer,CFSTR("DQD B3 gate source"),kMIDIProtocol_1_0,&source)))return 1;
    if(!check_status("destination create",MIDIDestinationCreateWithProtocol(peer,CFSTR("DQD B3 gate destination"),kMIDIProtocol_1_0,&destination,
        ^(const MIDIEventList*,void*){}))) {
        (void)check_status("source cleanup",MIDIEndpointDispose(source));
        return 1;
    }
    const bool visible=listed(source,true)&&listed(destination,false);
    std::printf("SNAPSHOT exact-fixture-listed=%d\n",int(visible));
    const bool add=anchor.trace->wait(source,destination,kMIDIMsgObjectAdded);
    const bool source_removed=check_status("source dispose",MIDIEndpointDispose(source));
    const bool destination_removed=check_status("destination dispose",MIDIEndpointDispose(destination));
    const bool remove=anchor.trace->wait(source,destination,kMIDIMsgObjectRemoved);
    const bool absent=!listed(source,true)&&!listed(destination,false);
    std::printf("SNAPSHOT exact-fixture-absent=%d\n",int(absent));
    if(!visible||!source_removed||!destination_removed||!absent)return 1;
    if(paused && (!add||!remove)) {
        std::puts("CONTROL now servicing prior external first-client loop");
        external.begin_service();
        const bool after_add=anchor.trace->wait(source,destination,kMIDIMsgObjectAdded);
        const bool after_remove=anchor.trace->wait(source,destination,kMIDIMsgObjectRemoved);
        std::printf("GATE failed before external pump; delayed-add=%d delayed-remove=%d\n",int(after_add),int(after_remove));
        // Exit 78 is reserved for a fully qualified delayed-delivery
        // characterization; any incomplete/invalid resumed trace fails.
        return after_add&&after_remove?78:1;
    }
    std::printf("GATE scenario=%s add=%d remove=%d\n",argv[1],int(add),int(remove));
    return add&&remove?0:1;
}
