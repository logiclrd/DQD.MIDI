// Test executable compiling the production backend to inspect native-owned
// registration, port and callback-ownership counts on the real provider.
// The independent peer is created externally; only its exact refs are used.
#define DM_RESOURCE_TRACE 1
#include "../../native/macos/backend.mm"
#include <chrono>
#include <cstdlib>

namespace {
unsigned assertions=0;
void dump_trace() noexcept {
    auto* r=registry();if(!r)return;
    // Never acquire the registry lock while holding a Core lock. CHECK
    // call sites below are outside both locks.
    std::lock_guard guard(r->mutex);auto trace=r->resource_trace;
    Notice note{};
    while(trace.pop(note))std::fprintf(stderr,"native notice kind=%u ref=%u parent=%u type=%u property=%s\n",
        unsigned(note.kind),unsigned(note.object),unsigned(note.parent),unsigned(note.type),note.property);
}
#define CHECK(x) do{++assertions;if(!(x)){std::fprintf(stderr,"resource test line %d: %s\n",__LINE__,#x);dump_trace();std::abort();}}while(0)
void check_ok(dm_status value,const dm_error& error,const char* operation,int line) {
    if(value!=DM_OK)std::fprintf(stderr,"resource operation line=%d %s status=%d domain=%u native=%lld %.*s\n",line,operation,value,error.domain,static_cast<long long>(error.code),int(error.length),reinterpret_cast<const char*>(error.text));
    CHECK(value==DM_OK);
}
#define ok(value,error) check_ok((value),(error),#value,__LINE__)
void pump() {if(!pthread_main_np())std::abort();(void)CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.001,false);}
struct Counts {unsigned ports=0,connected=0,registrations=0,routes=0,tickets=0;};
Counts counts(dm_context& ctx) {
    Counts result{};
    auto job=[&]() noexcept {
        reclaim(ctx);
        for(const auto& p:ctx.ports){result.ports+=p.ref!=0;result.connected+=p.connected;}
        {std::lock_guard guard(ctx.core->mutex);for(const auto& r:ctx.core->routes)result.routes+=r.gen!=0;}
        {auto* reg=registry();std::lock_guard guard(reg->mutex);for(auto* c:reg->contexts)result.registrations+=c!=nullptr;}
        result.tickets=tickets.load();
    };
    CHECK(ctx.anchor->invoke(job));
    return result;
}
}
int main(int argc,char** argv) {
    CHECK((argc==1||argc==3)&&pthread_main_np());
    MIDIEndpointRef source=0,destination=0;
    if(argc==3){
        source=MIDIEndpointRef(std::strtoul(argv[1],nullptr,10));
        destination=MIDIEndpointRef(std::strtoul(argv[2],nullptr,10));
        CHECK(source&&destination);
    }
    dm_error e{};uint64_t token=0;
    auto status=initialize_process(DM_PREP_BEGIN_DISPATCH,&token,&e);
    if(status==DM_PREPARE_MAIN_PENDING){
        ok(initialize_process(DM_PREP_IS_MAIN,&token,&e),e);
        ok(initialize_process(DM_PREP_MAIN,&token,&e),e);
        ok(initialize_process(DM_PREP_COMMIT,&token,&e),e);
    }else ok(status,e);
    Anchor* anchor=nullptr;ok(require_process(&anchor,&e),e);
    const auto first_client=anchor->client();CHECK(first_client);
    unsigned peak_tickets=0;
    for(unsigned cycle=0;cycle<4;++cycle){
        dm_context* ctx=nullptr;ok(create(&ctx,&e),e);CHECK(ctx);
        std::weak_ptr<Core> weak=ctx->core;
        auto base=counts(*ctx);CHECK(base.registrations==1&&!base.ports&&!base.routes);
        if(cycle==0&&argc==1){
            // Observe endpoint creation after the real context registers,
            // instead of acquiring a token before delayed initial Add events.
            std::puts("READY");std::fflush(stdout);
            unsigned s=0,d=0;CHECK(std::scanf("%u %u",&s,&d)==2&&s&&d);
            source=MIDIEndpointRef(s);destination=MIDIEndpointRef(d);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            for(;;){
                bool source_added=false,dest_added=false;
                {auto* r=registry();std::lock_guard guard(r->mutex);auto journal=r->resource_trace;Notice note{};
                 while(journal.pop(note))if(note.kind==NoticeKind::Added){
                     source_added|=note.object==source;dest_added|=note.object==destination;
                 }}
                bool stable=false;
                {std::lock_guard guard(ctx->core->mutex);stable=ctx->core->valid&&!ctx->core->dirty&&
                    observed(*ctx->core,source,DM_INPUT)&&observed(*ctx->core,destination,DM_OUTPUT);}
                if(source_added&&dest_added&&stable)break;
                CHECK(std::chrono::steady_clock::now()<deadline);pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        auto open_one=[&](MIDIEndpointRef ref,uint32_t dir){
            uint64_t presence_token=0,selection=0,gen=0;
            // Await the same authoritative readiness condition an ordinary
            // caller uses; do not compare a token from a pending snapshot.
            auto ready_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            for(;;){
                {std::lock_guard guard(ctx->core->mutex);auto* o=observed(*ctx->core,ref,dir);
                 if(o&&ctx->core->valid&&!ctx->core->dirty){
                     presence_token=o->info.presence;selection=o->info.selection[3];break;
                 }}
                CHECK(std::chrono::steady_clock::now()<ready_deadline);pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(presence_token&&selection);
            ok(begin(ctx,presence_token,selection,dir,3,&gen,&e),e);CHECK(gen);
            auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            for(;;){
                auto result=publish(ctx,gen,&e);
                if(result!=DM_PENDING){
                    if(result!=DM_OK){
                        std::lock_guard guard(ctx->core->mutex);
                        auto* r=route(*ctx->core,gen);
                        std::fprintf(stderr,"publish ref=%u dir=%u gen=%llu terminal=%u dirty=%d valid=%d ingress=%llu\n",
                            unsigned(ref),dir,static_cast<unsigned long long>(gen),r?r->terminal.reason:0,
                            ctx->core->dirty,ctx->core->valid,static_cast<unsigned long long>(ctx->core->ingress));
                    }
                    ok(result,e);break;
                }
                CHECK(std::chrono::steady_clock::now()<deadline);pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return gen;
        };
        for(unsigned round=0;round<25;++round){
            auto input=open_one(source,DM_INPUT),output=open_one(destination,DM_OUTPUT);
            auto active=counts(*ctx);CHECK(active.ports==2&&active.connected==1&&active.routes==2&&active.registrations==1);
            peak_tickets=std::max(peak_tickets,active.tickets);
            dm_terminal terminal_value{};
            auto close_checked=[&](uint64_t gen){
                close_route(ctx,gen,&terminal_value);
                if(terminal_value.reason!=DM_CLOSE||terminal_value.error.domain)
                    std::fprintf(stderr,"resource close cycle=%u round=%u gen=%llu reason=%u operation=%u domain=%u error=%lld %.*s\n",
                        cycle,round,static_cast<unsigned long long>(gen),terminal_value.reason,terminal_value.operation,
                        terminal_value.error.domain,static_cast<long long>(terminal_value.error.code),int(terminal_value.error.length),
                        reinterpret_cast<const char*>(terminal_value.error.text));
                CHECK(terminal_value.reason==DM_CLOSE&&!terminal_value.error.domain);release(ctx,gen);
            };
            close_checked(input);close_checked(output);
            auto idle=counts(*ctx);CHECK(!idle.ports&&!idle.connected&&!idle.routes&&idle.registrations==1);
        }
        shutdown(ctx);auto stopped=counts(*ctx);CHECK(!stopped.ports&&!stopped.routes&&!stopped.registrations&&!ctx->client&&!ctx->registered);
        destroy(ctx);CHECK(weak.expired());CHECK(anchor->client()==first_client);pump();
    }
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(tickets.load()&&std::chrono::steady_clock::now()<deadline){pump();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    std::printf("B3 real native resource counts: 4 contexts, 100 input and 100 output opens, zero registered/ports/routes after each teardown, peak callback tickets=%u after bounded idle=%u; anchor client=%u; %u assertions\n",
        peak_tickets,tickets.load(),unsigned(first_client),assertions);
    // Provider-held late blocks need not die by API return; observed count is
    // reported, not equated to a logical context leak. The weak cores expired.
}
