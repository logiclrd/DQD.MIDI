#include <CoreMIDI/CoreMIDI.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "protocol.hpp"

using namespace p3;
using namespace std::chrono_literals;
static int cleanupFailures = 0;
static void check(bool condition, const char* what) {
    if (!condition) { std::fprintf(stderr, "FAIL %s\n", what); std::exit(1); }
}
static OSStatus result(const char* what, OSStatus rc) {
    std::printf("NATIVE %s rc=%d\n", what, int(rc)); return rc;
}
static void ok(const char* what, OSStatus rc) { check(result(what, rc) == 0, what); }
static void cleanup(const char* what, OSStatus rc) {
    if (result(what, rc)) ++cleanupFailures;
}
static uint64_t threadID() {
    uint64_t id = 0;
    pthread_threadid_np(nullptr, &id);
    return id;
}
// Pump the first-client thread's native run loop in the probe's waits, not
// a GUI event loop. This is an experiment, not a production scheduling policy.
static void serviceRunLoop() {
    const auto rc = CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.002, false);
    if (rc == kCFRunLoopRunFinished || rc == kCFRunLoopRunStopped)
        std::this_thread::sleep_for(2ms);
}
template<class F> static bool waitFor(F predicate, int ms = 3000) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    do { if (predicate()) return true; serviceRunLoop(); }
    while (std::chrono::steady_clock::now() < until);
    return predicate();
}
// Bounded, append-only multi-producer trace; acquire/release publishes copied
// values. No callback logging, locks, allocation, blocking or borrowed pointers.
// Never recycle a slot. Incomplete reservations are conservatively not drained.
template<class T, unsigned Capacity> struct Trace {
    struct Slot { T value{}; std::atomic<bool> ready{false}; };
    Slot slots[Capacity];
    std::atomic<unsigned> reserved{0};
    std::atomic<bool> lost{false};
    void push(T value) noexcept {
        const unsigned i = reserved.fetch_add(1, std::memory_order_relaxed);
        if (i >= Capacity) { lost.store(true, std::memory_order_release); return; }
        slots[i].value = value;
        slots[i].ready.store(true, std::memory_order_release);
    }
    unsigned size() const {
        unsigned n = reserved.load(std::memory_order_acquire);
        if (n > Capacity) n = Capacity;
        unsigned i = 0;
        while (i < n && slots[i].ready.load(std::memory_order_acquire)) ++i;
        return i;
    }
    const T& at(unsigned i) const { return slots[i].value; }
};
struct Notice {
    uint32_t kind{}, object{}, type{}, parent{}, parentType{}, property{};
    int error{};
    uint64_t tick{}, thread{};
};
enum { Other, Offline, Private, UID, Name };
using Notices = Trace<Notice, 16384>;
static void notice(const MIDINotification* n, Notices& trace) noexcept {
    Notice v{};
    v.tick = mach_absolute_time(); v.thread = threadID(); v.kind = n->messageID;
    switch (n->messageID) {
        case kMIDIMsgObjectAdded: case kMIDIMsgObjectRemoved: {
            if (n->messageSize < sizeof(MIDIObjectAddRemoveNotification)) { trace.lost = true; return; }
            auto* a = reinterpret_cast<const MIDIObjectAddRemoveNotification*>(n);
            v.object = a->child; v.type = a->childType; v.parent = a->parent; v.parentType = a->parentType;
            break;
        }
        case kMIDIMsgPropertyChanged: {
            if (n->messageSize < sizeof(MIDIObjectPropertyChangeNotification)) { trace.lost = true; return; }
            auto* a = reinterpret_cast<const MIDIObjectPropertyChangeNotification*>(n);
            v.object = a->object; v.type = a->objectType;
            const auto p = a->propertyName;
            if (p) {
                if (CFEqual(p, kMIDIPropertyOffline)) v.property = Offline;
                else if (CFEqual(p, kMIDIPropertyPrivate)) v.property = Private;
                else if (CFEqual(p, kMIDIPropertyUniqueID)) v.property = UID;
                else if (CFEqual(p, kMIDIPropertyName) || CFEqual(p, kMIDIPropertyDisplayName)) v.property = Name;
            }
            break;
        }
        case kMIDIMsgIOError: {
            if (n->messageSize < sizeof(MIDIIOErrorNotification)) { trace.lost = true; return; }
            auto* a = reinterpret_cast<const MIDIIOErrorNotification*>(n);
            v.object = a->driverDevice; v.error = a->errorCode; break;
        }
        default: break;
    }
    trace.push(v);
}
struct Client {
    MIDIClientRef ref{};
    OSStatus create(std::shared_ptr<Notices> trace = {}) {
        if (trace) return result("MIDIClientCreateWithBlock(observer)", MIDIClientCreateWithBlock(
            CFSTR("DQD P3 observer"), &ref, ^(const MIDINotification* n) { notice(n, *trace); }));
        return result("MIDIClientCreateWithBlock(peer)", MIDIClientCreateWithBlock(CFSTR("DQD P3 peer"), &ref, nullptr));
    }
    void close() { if (ref) { cleanup("MIDIClientDispose", MIDIClientDispose(ref)); ref = 0; } }
    ~Client() { close(); }
};
struct IntProperty { OSStatus rc; SInt32 value; };
static IntProperty integer(MIDIObjectRef ref, CFStringRef name) {
    SInt32 value = 0; const auto rc = MIDIObjectGetIntegerProperty(ref, name, &value);
    return {rc, value};
}
static std::string str(MIDIObjectRef ref, CFStringRef property, OSStatus& rc) {
    CFStringRef s = nullptr; rc = MIDIObjectGetStringProperty(ref, property, &s);
    if (rc || !s) return "";
    const auto capacity = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
    std::vector<char> bytes(static_cast<size_t>(capacity));
    const bool converted = CFStringGetCString(s, bytes.data(), capacity, kCFStringEncodingUTF8);
    CFRelease(s);
    return converted ? std::string(bytes.data()) : "<UTF8 conversion failed>";
}
struct Key { MIDIEndpointRef ref; bool input; };
static bool listed(Key key) {
    const auto n = key.input ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
    for (ItemCount i = 0; i < n; ++i)
        if ((key.input ? MIDIGetSource(i) : MIDIGetDestination(i)) == key.ref) return true;
    return false;
}
struct Info {
    Key key; MIDIEntityRef entity{}; MIDIDeviceRef device{};
    IntProperty uid{}, offline{}, priv{}, entityOffline{}, deviceOffline{};
    OSStatus entityRc{}, deviceRc{}, nameRc{};
    std::string name;
    bool available() const {
        return (!offline.rc ? !offline.value : true) &&
               (!priv.rc ? !priv.value : true) &&
               (!entityOffline.rc ? !entityOffline.value : true) &&
               (!deviceOffline.rc ? !deviceOffline.value : true);
    }
};
static Info info(Key key, bool log = true) {
    Info i{}; i.key = key;
    i.uid = integer(key.ref, kMIDIPropertyUniqueID);
    i.offline = integer(key.ref, kMIDIPropertyOffline);
    i.priv = integer(key.ref, kMIDIPropertyPrivate);
    i.name = str(key.ref, kMIDIPropertyDisplayName, i.nameRc);
    i.entityRc = MIDIEndpointGetEntity(key.ref, &i.entity);
    if (!i.entityRc && i.entity) i.deviceRc = MIDIEntityGetDevice(i.entity, &i.device);
    if (i.entity) i.entityOffline = integer(i.entity, kMIDIPropertyOffline);
    if (i.device) i.deviceOffline = integer(i.device, kMIDIPropertyOffline);
    if (log) std::printf("INVENTORY %s ref=%u uid=%d/%d offline=%d/%d private=%d/%d entity=%u/%d device=%u/%d parentOffline=%d/%d,%d/%d nameRc=%d name=%s eligible=%d\n",
        key.input ? "source" : "destination", key.ref, i.uid.value, i.uid.rc, i.offline.value, i.offline.rc,
        i.priv.value, i.priv.rc, i.entity, i.entityRc, i.device, i.deviceRc,
        i.entityOffline.value, i.entityOffline.rc, i.deviceOffline.value, i.deviceOffline.rc,
        i.nameRc, i.name.c_str(), i.available());
    return i;
}
static void inventory() {
    for (bool input : {true, false}) {
        const auto n = input ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
        std::printf("INVENTORY %s count=%lu\n", input ? "sources" : "destinations", static_cast<unsigned long>(n));
        for (ItemCount i = 0; i < n; ++i) {
            const auto ref = input ? MIDIGetSource(i) : MIDIGetDestination(i);
            if (!ref) std::printf("INVENTORY concurrent enumeration null index=%lu\n", static_cast<unsigned long>(i));
            else info({ref, input});
        }
    }
}
struct Selection {
    Info endpoint; uint64_t token; unsigned begin; bool retired = false;
};
struct Observer {
    std::shared_ptr<Notices> trace = std::make_shared<Notices>();
    unsigned printed = 0; uint64_t next = 0;
    void dump() {
        const auto n = trace->size();
        for (; printed < n; ++printed) {
            const auto& v = trace->at(printed);
            std::printf("NOTICE seq=%u tick=%llu thread=%llu kind=%u ref=%u type=%u parent=%u parentType=%u property=%u error=%d\n",
                printed+1, (unsigned long long)v.tick, (unsigned long long)v.thread, v.kind,
                v.object, v.type, v.parent, v.parentType, v.property, v.error);
        }
        check(!trace->lost, "native notification capture overflow/malformed");
    }
    bool matches(const Notice& n, const Info& i) const {
        return n.object && (n.object == i.key.ref || n.object == i.entity || n.object == i.device);
    }
    bool loss(const Notice& n, const Info& i) const {
        // Offline/private notice alone is ambiguous: a later read cannot
        // distinguish offline->online from a redundant change.
        return (matches(n, i) &&
            (n.kind == kMIDIMsgObjectRemoved || n.kind == kMIDIMsgObjectAdded ||
             n.kind == kMIDIMsgIOError ||
             (n.kind == kMIDIMsgPropertyChanged && (n.property == Offline || n.property == Private)))) ||
            (n.kind == kMIDIMsgIOError && !n.object);
    }
    Selection select(Key k) {
        // Capture watermark before snapshot (registration already complete).
        const auto start = trace->size();
        check(listed(k), "selection must be enumerated");
        Selection s{info(k), ++next, start};
        check(current(s), "initial selection cannot have observed loss");
        std::printf("SELECT token=%llu ref=%u input=%d watermark=%u\n",
            (unsigned long long)s.token, k.ref, k.input, start);
        return s;
    }
    bool current(Selection& s, bool reconcile = true) {
        if (s.retired) return false;
        if (trace->lost || trace->size() != trace->reserved.load(std::memory_order_acquire)) return false;
        const auto n = trace->size();
        for (; s.begin < n; ++s.begin) {
            if (loss(trace->at(s.begin), s.endpoint)) s.retired = true;
        }
        if (reconcile && (!listed(s.endpoint.key) || !info(s.endpoint.key, false).available())) s.retired = true;
        if (s.retired) std::printf("RETIRE token=%llu ref=%u\n", (unsigned long long)s.token, s.endpoint.key.ref);
        return !s.retired && !trace->lost && trace->reserved.load(std::memory_order_acquire) == n;
    }
    bool seen(unsigned start, uint32_t kind, uint32_t ref, unsigned property = 0) const {
        const auto n = trace->size();
        for (auto i = start; i < n; ++i) {
            const auto& v = trace->at(i);
            if (v.kind == kind && v.object == ref && (!property || v.property == property)) return true;
        }
        return false;
    }
};
struct Received { Message message; uint64_t tick, nativeTick, thread, generation; bool live, refcon; };
struct Capture {
    const uint64_t generation;
    std::atomic<bool> active{true};
    std::atomic<unsigned> terminals{0};
    Trace<Received, 2048> records;
    std::atomic<unsigned> malformed{0}, packetCount{0}, callbacks{0};
    explicit Capture(uint64_t gen) : generation(gen) {}
    void terminal() {
        if (active.exchange(false)) ++terminals;
    }
    void receive(const MIDIEventList* list, void* refcon, bool isInput) noexcept {
        auto tick = mach_absolute_time(); auto tid = threadID();
        ++callbacks;
        if (list->protocol != kMIDIProtocol_1_0) { ++malformed; return; }
        const MIDIEventPacket* p = &list->packet[0];
        for (UInt32 j = 0; j < list->numPackets; ++j) {
            ++packetCount;
            const bool valid = decode(p->words, p->wordCount, [&](Message m) {
                records.push({m, tick, p->timeStamp, tid, generation, active.load(),
                              isInput ? refcon == this : refcon == nullptr});
            });
            if (!valid) ++malformed;
            p = MIDIEventPacketNext(p);
        }
    }
};
static uint64_t nextGeneration = 0;
struct Input {
    MIDIPortRef port{}; MIDIEndpointRef source{}; bool connected{};
    std::shared_ptr<Capture> capture = std::make_shared<Capture>(++nextGeneration);
    OSStatus open(MIDIClientRef c, MIDIEndpointRef s) {
        source = s; auto state = capture;
        auto rc = result("MIDIInputPortCreateWithProtocol", MIDIInputPortCreateWithProtocol(
            c, CFSTR("DQD P3 input"), kMIDIProtocol_1_0, &port,
            ^(const MIDIEventList* list, void* con) { state->receive(list, con, true); }));
        if (rc) return rc;
        rc = result("MIDIPortConnectSource", MIDIPortConnectSource(port, s, state.get()));
        connected = !rc;
        std::printf("INPUT generation=%llu source=%u port=%u refcon=%p\n",
            (unsigned long long)capture->generation, s, port, static_cast<void*>(state.get()));
        return rc;
    }
    void close(bool stale = false) {
        capture->terminal();
        if (port) {
            if (connected) {
                auto rc = result("MIDIPortDisconnectSource", MIDIPortDisconnectSource(port, source));
                if (rc && !stale) ++cleanupFailures;
            }
            cleanup("MIDIPortDispose(input)", MIDIPortDispose(port)); port = 0;
        }
    }
    ~Input() { close(); }
};
struct Endpoint {
    MIDIEndpointRef ref{}; bool input{};
    std::shared_ptr<Capture> capture;
    void create(MIDIClientRef c, bool src, CFStringRef name = CFSTR("DQD P3 duplicate ☃")) {
        input = src;
        if (src) ok("MIDISourceCreateWithProtocol", MIDISourceCreateWithProtocol(c, name, kMIDIProtocol_1_0, &ref));
        else {
            capture = std::make_shared<Capture>(++nextGeneration); auto state = capture;
            ok("MIDIDestinationCreateWithProtocol", MIDIDestinationCreateWithProtocol(c, name,
                kMIDIProtocol_1_0, &ref, ^(const MIDIEventList* list, void* con) { state->receive(list, con, false); }));
        }
        check(ref != 0, "created ref");
        info({ref, input});
    }
    void close() {
        if (capture) capture->terminal();
        if (ref) { cleanup("MIDIEndpointDispose", MIDIEndpointDispose(ref)); ref = 0; }
    }
    ~Endpoint() { close(); }
};
struct Output {
    MIDIPortRef port{};
    void create(MIDIClientRef c) { ok("MIDIOutputPortCreate", MIDIOutputPortCreate(c, CFSTR("DQD P3 output"), &port)); }
    void close() { if (port) { cleanup("MIDIPortDispose(output)", MIDIPortDispose(port)); port = 0; } }
    ~Output() { close(); }
};
// align and size storage using the SDK struct, with room for several packets.
struct List {
    alignas(MIDIEventList) unsigned char bytes[4096]{};
    MIDIEventList* list = reinterpret_cast<MIDIEventList*>(bytes);
    MIDIEventPacket* tail = MIDIEventListInit(list, kMIDIProtocol_1_0);
    void add(const std::vector<uint32_t>& words, uint64_t time = 0) {
        tail = MIDIEventListAdd(list, sizeof(bytes), tail, time, words.size(), words.data());
        check(tail != nullptr, "MIDIEventListAdd");
    }
};
static OSStatus emit(MIDIEndpointRef source, const std::vector<uint32_t>& words) {
    List list; list.add(words);
    return result("MIDIReceivedEventList", MIDIReceivedEventList(source, list.list));
}
static OSStatus send(MIDIPortRef port, MIDIEndpointRef dest, uint32_t word) {
    List list; list.add({word});
    return result("MIDISendEventList", MIDISendEventList(port, dest, list.list));
}
static bool locallySend(Observer& o, Selection& s, const Output& out, int channel, int program) {
    if (!out.port || s.endpoint.key.input || !pcValid(channel, program) || !o.current(s)) {
        std::puts("LOCAL reject PC (no native call)"); return false;
    }
    const auto rc = send(out.port, s.endpoint.key.ref, cv(0xc0u + unsigned(channel), unsigned(program)));
    return !rc && o.current(s);
}
static void expect(const std::shared_ptr<Capture>& c, unsigned start, const std::vector<uint32_t>& words) {
    check(waitFor([&]{ return c->records.size() >= start + words.size(); }), "receive timeout");
    check(!c->records.lost && !c->malformed, "receive capture loss/framing");
    for (unsigned i = 0; i < words.size(); ++i) {
        const auto& r = c->records.at(start + i);
        std::printf("RECV generation=%llu seq=%u nativeTick=%llu ingressMachTick=%llu thread=%llu word=%08x group=%u supported=%d length=%u live=%d refcon=%d\n",
            (unsigned long long)r.generation, start+i+1, (unsigned long long)r.nativeTick,
            (unsigned long long)r.tick, (unsigned long long)r.thread, r.message.word, r.message.group,
            r.message.supported, r.message.length, r.live, r.refcon);
        check(r.message.word == words[i] && r.refcon && r.live, "exact receive/order/refcon/live");
    }
    check(c->records.size() == start + words.size(), "unexpected duplicate/extra receive");
}
static void settleDelay() { (void)waitFor([]{ return false; }, 100); }
static void settled(Observer& o, unsigned start, uint32_t kind, uint32_t ref, unsigned property = 0) {
    const bool seen = waitFor([&]{ return o.seen(start, kind, ref, property); });
    o.dump();
    if (!seen) std::printf("NOTICE missing kind=%u ref=%u property=%u published=%u reserved=%u with run-loop pump\n",
        kind, ref, property, o.trace->size(), o.trace->reserved.load());
    check(seen, "expected topology notification (headless with run-loop pump)");
}
static bool safeOld(Key old, Key replacement) {
    // Only test refs now absent or confirmed to be our own replacement in
    // this direction. No UID fallback, no traffic to discovered third parties.
    if (old.ref == replacement.ref && old.input == replacement.input) return true;
    if (!listed(old) && integer(old.ref, kMIDIPropertyUniqueID).rc != 0) return true;
    std::puts("SKIP old ref currently belongs to something other than fixture replacement");
    return false;
}
static void setUID(Endpoint& e, IntProperty old) {
    if (old.rc) { std::puts("UID reuse unavailable: original query failed"); return; }
    const auto rc = result("MIDIObjectSetIntegerProperty(uniqueID)", MIDIObjectSetIntegerProperty(e.ref, kMIDIPropertyUniqueID, old.value));
    auto actual = integer(e.ref, kMIDIPropertyUniqueID);
    MIDIObjectRef found = 0; MIDIObjectType type = kMIDIObjectType_Other;
    auto lookup = result("MIDIObjectFindByUniqueID(diagnostic only)", MIDIObjectFindByUniqueID(old.value, &found, &type));
    std::printf("UID requested=%d actual=%d/%d assignment=%d lookup=%u type=%u rc=%d\n",
        old.value, actual.value, actual.rc, rc, found, unsigned(type), lookup);
    if (!rc) check(!actual.rc && actual.value == old.value && !lookup && found == e.ref, "UID setter/lookup");
}
static int suite(bool smoke) {
    Observer o; Client observer, peer;
    if (observer.create(o.trace)) { std::puts("UNAVAILABLE native client initialization"); return 77; }
    inventory();
    if (smoke) { observer.close(); o.dump(); return cleanupFailures ? 1 : 0; }
    if (peer.create()) { std::puts("UNAVAILABLE separate fixture client"); return 77; }
    Endpoint a, b, sink, alternative;
    auto mark = o.trace->size();
    a.create(peer.ref, true); b.create(peer.ref, true);
    sink.create(peer.ref, false); alternative.create(peer.ref, false);
    // Repeat the no-pump control on the same process before servicing the
    // run loop: a delayed real notice after pumping is more discriminating
    // than simply extending the original timeout.
    std::this_thread::sleep_for(300ms);
    o.dump();
    unsigned added = 0;
    for (auto* e : {&a, &b, &sink, &alternative})
        if (o.seen(mark, kMIDIMsgObjectAdded, e->ref)) ++added;
    std::printf("NOTICE_CONTROL beforePump added=%u/4 elapsedMs=300 thread=%llu\n",
        added, (unsigned long long)threadID());
    for (auto* e : {&a, &b, &sink, &alternative}) settled(o, mark, kMIDIMsgObjectAdded, e->ref);
    std::puts("NOTICE_CONTROL afterPump added=4/4");
    check(a.ref != b.ref && sink.ref != alternative.ref, "duplicate names separate refs");
    auto source = o.select({a.ref,true}); auto other = o.select({b.ref,true});
    auto dest = o.select({sink.ref,false}); auto otherDest = o.select({alternative.ref,false});
    // Initial snapshot mutation: create candidate, take provisional snapshot,
    // delete before publication, wait for actual removal notification.
    Endpoint startup; mark = o.trace->size(); startup.create(peer.ref,true);
    settled(o, mark, kMIDIMsgObjectAdded, startup.ref);
    auto candidate = o.select({startup.ref,true}); mark = o.trace->size();
    const auto provisional = startup.ref; startup.close();
    settled(o, mark, kMIDIMsgObjectRemoved, provisional);
    check(!o.current(candidate) && o.current(other) && o.current(dest), "startup reconcile");
    // Metadata and active UID collision, only fixture-owned endpoints.
    mark = o.trace->size();
    const auto rename = result("MIDIObjectSetStringProperty(name)", MIDIObjectSetStringProperty(a.ref, kMIDIPropertyName, CFSTR("DQD P3 renamed 日本語")));
    if (!rename) {
        settled(o, mark, kMIDIMsgPropertyChanged, a.ref, Name);
        info({a.ref,true});
    }
    check(o.current(source) && o.current(other) && o.current(dest), "rename unrelated token stability");
    const auto collisionUID = integer(b.ref,kMIDIPropertyUniqueID);
    if (!collisionUID.rc) setUID(a, collisionUID);
    settleDelay(); o.dump();
    check(o.current(source) && o.current(other), "UID change does not automatically replace endpoint");
    std::puts("P3-T2 controlled topology PASS");

    Input input, second, unaffected;
    ok("open A", input.open(observer.ref,a.ref));
    ok("open A independently", second.open(observer.ref,a.ref));
    ok("open B", unaffected.open(observer.ref,b.ref));
    check(o.current(source) && o.current(other), "post-open token guard");
    std::vector<uint32_t> expected;
    for (unsigned channel : {0u,15u}) {
        expected.push_back(cv(0x80+channel,0,127));
        expected.push_back(cv(0x90+channel,127,0));
        expected.push_back(cv(0x90+channel,0,127));
        expected.push_back(cv(0xa0+channel,127,0));
        expected.push_back(cv(0xb0+channel,0,127));
        expected.push_back(cv(0xc0+channel,0));
        expected.push_back(cv(0xc0+channel,127));
        expected.push_back(cv(0xd0+channel,127));
        expected.push_back(cv(0xd0+channel,0));
        expected.push_back(cv(0xe0+channel,0,0));
        expected.push_back(cv(0xe0+channel,0,64));
        expected.push_back(cv(0xe0+channel,127,127));
        expected.push_back(cv(0xe0+channel,42,91));
    }
    for (int i=0; i<20; ++i) expected.push_back(cv(0x90,60,100));
    List multi;
    const auto now = mach_absolute_time();
    multi.add(std::vector<uint32_t>(expected.begin(), expected.begin()+22),now-1);
    multi.add(std::vector<uint32_t>(expected.begin()+22,expected.end()),now);
    std::printf("STIMULUS packets=%u words=%zu\n", multi.list->numPackets,expected.size());
    check(multi.list->numPackets >= 2, "multi-packet fixture");
    ok("multi-packet input", MIDIReceivedEventList(a.ref,multi.list));
    expect(input.capture,0,expected); expect(second.capture,0,expected);
    check(unaffected.capture->records.size()==0,"independent source silence");
    std::printf("P3-T3 exact group-zero PASS packetsReceived=%u/%u\n",input.capture->packetCount.load(),second.capture->packetCount.load());
    // Real host characterization (don't assume the host retains unsupported
    // system events or group numbers through a protocol conversion).
    const auto before = input.capture->records.size();
    ok("group/system characterization",emit(a.ref,{cv(0x90,62,1,3),0x10f80000,cv(0x90,63,2)}));
    settleDelay();
    for (auto i=before;i<input.capture->records.size();++i) {
        const auto& r=input.capture->records.at(i);
        std::printf("GROUP_SYSTEM word=%08x group=%u supported=%d\n",r.message.word,r.message.group,r.message.supported);
    }
    bool continuation=false;
    for (auto i=before;i<input.capture->records.size();++i)
        continuation |= input.capture->records.at(i).message.word==cv(0x90,63,2);
    check(continuation,"continuation after nonzero group/system message");
    // Optional legacy byte source conversion (only fixture-owned).
    MIDIEndpointRef legacy=0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    auto legacyRc=result("MIDISourceCreate(legacy)",MIDISourceCreate(peer.ref,CFSTR("DQD P3 legacy"),&legacy));
    if (!legacyRc) {
        Input legacyInput;
        ok("legacy source connect",legacyInput.open(observer.ref,legacy));
        alignas(MIDIPacketList) unsigned char storage[1024]{};
        auto* list=reinterpret_cast<MIDIPacketList*>(storage);
        auto* packet=MIDIPacketListInit(list);
        const Byte bytes[]={0x90,64,0,65,10,0xf8,66,11,0x80,64,37};
        packet=MIDIPacketListAdd(list,sizeof(storage),packet,0,sizeof(bytes),bytes);
        check(packet,"legacy packet construction");
        auto rc=result("MIDIReceived(legacy)",MIDIReceived(legacy,list));
        settleDelay();
        for (unsigned i=0;i<legacyInput.capture->records.size();++i)
            std::printf("LEGACY_CONVERSION rc=%d word=%08x\n",rc,legacyInput.capture->records.at(i).message.word);
        legacyInput.close(); cleanup("MIDIEndpointDispose(legacy)",MIDIEndpointDispose(legacy));
    }
#pragma clang diagnostic pop

    Output out, out2; out.create(observer.ref); out2.create(observer.ref);
    check(locallySend(o,dest,out,0,0) && locallySend(o,dest,out,15,127),"PC output");
    expect(sink.capture,0,{cv(0xc0,0),cv(0xcf,127)}); settleDelay();
    check(alternative.capture->records.size()==0,"same-name other sink not addressed");
    check(!locallySend(o,dest,out,-1,0) && !locallySend(o,dest,out,16,0) &&
          !locallySend(o,dest,out,0,128) && !locallySend(o,source,out,0,1),"negative PC validation");
    check(locallySend(o,otherDest,out2,2,7),"independent logical output");
    expect(alternative.capture,0,{cv(0xc2,7)});
    std::puts("P3-T4 PASS");

    // Fault injection: retain old logical tokens; raw test calls bypass
    // observation even though the journal continues receiving actual notices.
    const Key oldSource{a.ref,true}, oldDest{sink.ref,false};
    const auto oldSourceUID=integer(a.ref,kMIDIPropertyUniqueID), oldDestUID=integer(sink.ref,kMIDIPropertyUniqueID);
    auto oldInputCount=input.capture->records.size(), oldSecondCount=second.capture->records.size();
    mark=o.trace->size();
    std::puts("FAULT hold observation application for raw stale experiments; callbacks still capture");
    a.close(); sink.close();
    Endpoint replacement, replacementDest;
    replacement.create(peer.ref,true); replacementDest.create(peer.ref,false);
    setUID(replacement,oldSourceUID); setUID(replacementDest,oldDestUID);
    std::printf("REPLACEMENT oldSource=%u newSource=%u same=%d oldDest=%u newDest=%u same=%d\n",
        oldSource.ref,replacement.ref,oldSource.ref==replacement.ref,oldDest.ref,replacementDest.ref,oldDest.ref==replacementDest.ref);
    info(oldSource); info(oldDest);
    // Existing port still has the selected destination's exact old ref;
    // fresh logical output has its own port but no native destination binding.
    if (safeOld(oldDest,{replacementDest.ref,false})) {
        auto rc=send(out.port,oldDest.ref,cv(0xc0,42));
        settleDelay();
        auto count=replacementDest.capture->records.size();
        std::printf("STALE_EXISTING output rc=%d replacementReceipts=%u\n",rc,count);
        Output stale; stale.create(observer.ref);
        if (safeOld(oldDest,{replacementDest.ref,false})) {
            rc=send(stale.port,oldDest.ref,cv(0xc0,43)); settleDelay();
            std::printf("STALE_NEW output rc=%d replacementReceiptsDelta=%u\n",rc,replacementDest.capture->records.size()-count);
        }
        stale.close();
    }
    Input staleInput;
    if (safeOld(oldSource,{replacement.ref,true}))
        std::printf("STALE_NEW input connection rc=%d\n",staleInput.open(observer.ref,oldSource.ref));
    ok("replacement virtual source stimulus",emit(replacement.ref,{cv(0x90,72,99)}));
    settleDelay();
    std::printf("STALE input existingDelta=%u secondDelta=%u newReceipts=%u\n",
        input.capture->records.size()-oldInputCount,second.capture->records.size()-oldSecondCount,staleInput.capture->records.size());
    for (const auto& capture : {replacementDest.capture, input.capture, second.capture, staleInput.capture}) {
        const unsigned start = capture == input.capture ? oldInputCount : capture == second.capture ? oldSecondCount : 0;
        for (unsigned i=start; i<capture->records.size(); ++i)
            std::printf("STALE_RECEIPT generation=%llu seq=%u word=%08x refcon=%d\n",
                (unsigned long long)capture->generation, i+1, capture->records.at(i).message.word, capture->records.at(i).refcon);
    }
    settled(o,mark,kMIDIMsgObjectRemoved,oldSource.ref);
    settled(o,mark,kMIDIMsgObjectRemoved,oldDest.ref);
    check(!o.current(source) && !o.current(dest) && o.current(other) && o.current(otherDest),"observed loss retains unrelated tokens");
    check(!locallySend(o,dest,out,0,44),"known stale output no native call");
    input.close(true); second.close(true); staleInput.close(true); out.close();
    check(input.capture->terminals==1 && second.capture->terminals==1,"one terminal per old input");
    settleDelay();
    auto freshSource=o.select({replacement.ref,true}); auto freshDest=o.select({replacementDest.ref,false});
    check(freshSource.token!=source.token && freshDest.token!=dest.token,"fresh tokens");
    Input fresh; ok("fresh selected source",fresh.open(observer.ref,replacement.ref));
    check(o.current(freshSource),"post-open valid");
    ok("fresh source stimulus",emit(replacement.ref,{cv(0x91,73,100)}));
    expect(fresh.capture,0,{cv(0x91,73,100)});
    Output freshOut; freshOut.create(observer.ref);
    auto destStart=replacementDest.capture->records.size();
    check(locallySend(o,freshDest,freshOut,0,45),"fresh selected destination");
    expect(replacementDest.capture,destStart,{cv(0xc0,45)});
    check(locallySend(o,otherDest,out2,2,8),"unrelated output after loss");
    expect(alternative.capture,1,{cv(0xc2,8)});
    ok("unrelated source after loss",emit(b.ref,{cv(0x90,74,100)}));
    expect(unaffected.capture,0,{cv(0x90,74,100)});
    // Candidate native open succeeds, removal occurs before publication.
    Endpoint post; mark=o.trace->size(); post.create(peer.ref,true);
    settled(o,mark,kMIDIMsgObjectAdded,post.ref);
    auto postToken=o.select({post.ref,true});
    Input pending; ok("post-barrier candidate open",pending.open(observer.ref,post.ref));
    mark=o.trace->size(); const auto postRef=post.ref; post.close();
    settled(o,mark,kMIDIMsgObjectRemoved,postRef);
    check(!o.current(postToken),"post-native result guard rejects unpublished candidate");
    pending.close(true);
    check(!o.current(postToken),"pre-native guard rejects stale token");

    // Bounded churn; no assumption of sequential allocation or nonreuse.
    std::set<MIDIEndpointRef> refs; unsigned repeated=0, originalReuse=0;
    for (int i=0;i<100;++i) {
        Endpoint churn; churn.create(peer.ref,true,CFSTR("DQD P3 churn"));
        if (!refs.insert(churn.ref).second) ++repeated;
        if (churn.ref==oldSource.ref) ++originalReuse;
        churn.close();
    }
    std::printf("CHURN creations=100 distinct=%zu repeated=%u originalRefReuse=%u\n",refs.size(),repeated,originalReuse);
    settleDelay(); o.dump();
    std::puts("P3-T5 controlled guards PASS; raw stale routing/ref reuse is characterization, see logs");

    // Offline property-only experiment, never mutate unrelated endpoints.
    const auto offlineMark=o.trace->size();
    auto prop=result("set fixture offline",MIDIObjectSetIntegerProperty(replacement.ref,kMIDIPropertyOffline,1));
    if (!prop) {
        info({replacement.ref,true});
        settleDelay();
        auto start=fresh.capture->records.size();
        auto rc=emit(replacement.ref,{cv(0x90,75,1)}); settleDelay();
        std::printf("OFFLINE property-only native emit rc=%d delta=%u listed=%d\n",rc,fresh.capture->records.size()-start,listed({replacement.ref,true}));
        check(!o.current(freshSource),"offline local retire");
        ok("set fixture online",MIDIObjectSetIntegerProperty(replacement.ref,kMIDIPropertyOffline,0));
        settleDelay(); o.dump(); info({replacement.ref,true});
        std::printf("OFFLINE notice=%d\n",o.seen(offlineMark,kMIDIMsgPropertyChanged,replacement.ref,Offline));
        start=fresh.capture->records.size();
        rc=emit(replacement.ref,{cv(0x90,76,1)}); settleDelay();
        std::printf("ONLINE native emit rc=%d oldCaptureDelta=%u\n",rc,fresh.capture->records.size()-start);
        check(!o.current(freshSource),"no automatic revival");
        // rapid transitions: later read cannot establish historical values
        mark=o.trace->size();
        ok("rapid offline",MIDIObjectSetIntegerProperty(replacement.ref,kMIDIPropertyOffline,1));
        ok("rapid online",MIDIObjectSetIntegerProperty(replacement.ref,kMIDIPropertyOffline,0));
        settleDelay(); o.dump();
        std::printf("RAPID offlineNotice=%d current=%d\n",o.seen(mark,kMIDIMsgPropertyChanged,replacement.ref,Offline),integer(replacement.ref,kMIDIPropertyOffline).value);
    } else std::puts("OFFLINE setter unsupported; actual driver/parent loss unqualified");
    // Synthetic policy input and bounded loss, no claim of native overflow.
    auto fake=other.endpoint;
    Notice parent{}; parent.kind=kMIDIMsgObjectRemoved; parent.object=12345; fake.device=12345;
    check(o.loss(parent,fake),"synthetic parent removal");
    parent.kind=kMIDIMsgPropertyChanged; parent.property=Offline;
    check(o.loss(parent,fake),"synthetic parent offline ambiguity");
    parent.property=Name; check(!o.loss(parent,fake),"metadata does not retire");
    Trace<int,1> tiny; tiny.push(1); tiny.push(2); check(tiny.lost,"synthetic bounded ingress loss");
    Observer injected; Selection injectedToken{other.endpoint,1,0};
    injected.trace->lost=true;
    check(!injected.current(injectedToken,false),"synthetic history loss rejects operation");
    fresh.close();
    std::puts("P3-T6 local policy PASS; property/parent/error evidence separately classified");

    // Reopen while traffic remains active; a stable independent connection
    // sees every stimulus. Fresh port block captures its own generation.
    for (unsigned i=0;i<100;++i) {
        Input transient;
        ok("transient open",transient.open(observer.ref,b.ref));
        const unsigned start=unaffected.capture->records.size();
        const auto word=cv(0x90,80+(i%20),99);
        ok("first cycle stimulus",emit(b.ref,{word}));
        expect(transient.capture,0,{word});
        expect(unaffected.capture,start,{word});
        // Enqueue a second stimulus, immediately close without waiting for
        // its delivery. Raw late entries are not application deliveries.
        ok("queued cycle stimulus",emit(b.ref,{word}));
        auto old=transient.capture;
        transient.close();
        check(old->terminals==1 && !old->active,"terminal generation");
        expect(unaffected.capture,start+1,{word});
        Input reopened; ok("cycle reopen",reopened.open(observer.ref,b.ref));
        const auto nextWord=cv(0x91,81+(i%20),100);
        ok("fresh generation stimulus",emit(b.ref,{nextWord}));
        expect(reopened.capture,0,{nextWord});
        expect(unaffected.capture,start+2,{nextWord});
        reopened.close();
        check(reopened.capture->terminals==1,"reopened terminal");
        unsigned late=0;
        for (unsigned j=0;j<old->records.size();++j) if (!old->records.at(j).live) ++late;
        check(!old->records.lost && !old->malformed,"old capture no loss/framing");
        std::printf("CYCLE %u oldGen=%llu newGen=%llu oldRawCount=%u late=%u oldOwners=%ld\n",i+1,
            (unsigned long long)old->generation,(unsigned long long)reopened.capture->generation,old->records.size(),late,old.use_count());
    }
    // Independent context on peer client; stop observer's active ports and
    // client, then prove continued traffic in another context.
    Client independent; ok("independent context",independent.create());
    Input survivor; ok("independent input",survivor.open(independent.ref,b.ref));
    unaffected.close(); freshOut.close(); out2.close(); observer.close();
    ok("after observer context stop",emit(b.ref,{cv(0x90,99,99)}));
    expect(survivor.capture,0,{cv(0x90,99,99)});
    survivor.close(); independent.close();
    replacement.close(); replacementDest.close(); b.close(); alternative.close();
    peer.close(); o.dump();
    check(!cleanupFailures,"cleanup failures");
    std::puts("P3-T7 bounded close/reopen, independent context PASS");
    return 0;
}

// Fresh process mode: the first CoreMIDI client is created on a private
// worker; the process main thread never services its own run loop. Verify
// actual add and remove notices, not just successful inventory polling.
static int workerNotifications() {
    std::printf("NOTICE_WORKER first-client thread=%llu; main thread waiting in join\n",
        (unsigned long long)threadID());
    Observer o; Client observer, peer;
    if (observer.create(o.trace)) return 77;
    if (peer.create()) return 77;
    Endpoint e;
    const auto start = o.trace->size();
    e.create(peer.ref, true, CFSTR("DQD P3 worker notice"));
    const auto ref = e.ref;
    std::this_thread::sleep_for(300ms);
    const bool before = o.seen(start, kMIDIMsgObjectAdded, ref);
    o.dump();
    std::printf("NOTICE_WORKER beforePump added=%d elapsedMs=300\n", before);
    const bool added = waitFor([&]{ return o.seen(start, kMIDIMsgObjectAdded, ref); });
    o.dump();
    const auto removal = o.trace->size();
    e.close();
    const bool removed = waitFor([&]{ return o.seen(removal, kMIDIMsgObjectRemoved, ref); });
    o.dump();
    peer.close(); observer.close();
    o.dump();
    std::printf("NOTICE_WORKER afterPump added=%d removed=%d cleanupFailures=%d\n",
        added, removed, cleanupFailures);
    return added && removed && !cleanupFailures ? 0 : 1;
}

static int lifecycle(const char* mode) {
    const bool anchorMode=std::strcmp(mode,"anchor")==0, otherMode=std::strcmp(mode,"other")==0;
    Client retained;
    if (anchorMode || otherMode) {
        if (retained.create()) return 77;
        std::printf("LIFECYCLE retained %s client=%u\n",mode,retained.ref);
    }
    Output otherPort;
    if (otherMode) otherPort.create(retained.ref);
    unsigned completed=0;
    for (int i=0;i<20;++i) {
        Client context;
        if (context.create()) {
            std::printf("LIFECYCLE mode=%s recreation failure cycle=%d completed=%u\n",mode,i,completed);
            if (!i) return 77;
            return 2; // result to review, not a passing restart test
        }
        Output port; port.create(context.ref); port.close();
        context.close(); ++completed;
        // Not a server restart or assertion that no other process has clients.
        std::this_thread::sleep_for(100ms);
    }
    if (anchorMode) {
        std::printf("LIFECYCLE anchor=%u intentionally retained until process exit; no ports/callback\n",retained.ref);
        retained.ref=0;
    } else { otherPort.close(); retained.close(); }
    std::printf("LIFECYCLE mode=%s completed=%u cleanupFailures=%d\n",mode,completed,cleanupFailures);
    return cleanupFailures ? 1 : 0;
}
int main(int argc, char** argv) {
    std::setvbuf(stdout,nullptr,_IOLBF,0);
    mach_timebase_info_data_t tb{};
    check(mach_timebase_info(&tb)==KERN_SUCCESS,"mach_timebase_info");
    if (argc!=2) { std::puts("usage: probe smoke|suite|notify-worker|solo|other|anchor"); return 64; }
    const bool worker = !std::strcmp(argv[1],"notify-worker");
    const bool pumped = worker || !std::strcmp(argv[1],"suite");
    std::printf("HOST mainThread=%llu clock=mach_absolute_time numer=%u denom=%u pump=%s\n",
        (unsigned long long)threadID(),tb.numer,tb.denom,
        worker ? "worker" : pumped ? "main" : "none");
    int rc=64;
    if (!std::strcmp(argv[1],"smoke")) rc=suite(true);
    else if (!std::strcmp(argv[1],"suite")) rc=suite(false);
    else if (worker) {
        std::thread t([&]{ rc = workerNotifications(); });
        t.join();
    }
    else if (!std::strcmp(argv[1],"solo") || !std::strcmp(argv[1],"other") || !std::strcmp(argv[1],"anchor")) rc=lifecycle(argv[1]);
    std::printf("RUN mode=%s status=%d\n",argv[1],rc);
    return rc;
}
