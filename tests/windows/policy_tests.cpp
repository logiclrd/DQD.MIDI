// Native Windows policy model: no WinRT activation or fake port I/O claimed.
#include "../../native/windows/state.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#include <thread>
using namespace dm_windows;
static unsigned assertions;
static void check(bool value,const char* description) {
    ++assertions;
    if(!value){std::cerr<<"FAIL: "<<description<<'\n';std::exit(1);}
}
static Core::RouteType& open(Core& c, Identity& id,bool publish=true) {
    auto* o=observed(c,id.key,id.direction);
    check(o!=nullptr,"select exact observation");
    uint64_t gen=0;
    check(reserve(c,o->info.presence,o->info.selection[0],id.direction,0,&gen)==DM_OK,"reserve generation");
    auto* r=route(c,gen);
    check(can_publish(c,*r),"guard");
    r->published=publish;
    return *r;
}
static void topology() {
    auto p=std::make_unique<Core>();auto& c=*p;
    c.epoch=7;
    added(c,DM_INPUT,L"ExactID",L"same",true);
    added(c,DM_OUTPUT,L"ExactID",L"same",true);
    added(c,DM_INPUT,L"exactid",L"same",true);
    added(c,DM_INPUT,L"disabled",L"same",false);
    auto* a=find_id(c,DM_INPUT,L"ExactID");
    auto* b=find_id(c,DM_OUTPUT,L"ExactID");
    auto* d=find_id(c,DM_INPUT,L"exactid");
    check(a&&b&&d&&a->key!=b->key&&a->key!=d->key,"ordinal and directional keys");
    check(std::memcmp(a->labels.detail,b->labels.detail,DM_TEXT)!=0,"visible disambiguation");
    check(!observed(c,find_id(c,DM_INPUT,L"disabled")->key,DM_INPUT),"disabled omitted");
    check(c.changes.count==0,"initial reconciliation does not queue synthetic changes");
    c.ready=true;
    auto& r=open(c,*a);
    auto& other=open(c,*b);
    auto old=r.presence,sel=r.selection;
    updated(c,DM_INPUT,L"ExactID",false,false,true,L"renamed");
    auto* o=observed(c,a->key,DM_INPUT);
    check(o->info.presence==old&&o->info.selection[0]==sel,"metadata delta preserves presence");
    check(enter(c,DM_INPUT,7),"watcher ingress");
    check(!usable(c,r)&&usable(c,other),"ingress fences affected direction only");
    removed(c,DM_INPUT,L"ExactID");
    leave(c,DM_INPUT,7);
    check(r.terminal.reason==DM_ROUTE_LOST&&!other.terminal.reason,"removal retires exact presence only");
    added(c,DM_INPUT,L"ExactID",L"replacement",true);a=find_id(c,DM_INPUT,L"ExactID");
    auto& fresh=open(c,*a,false);
    check(fresh.presence!=old&&fresh.selection!=sel&&fresh.gen!=r.gen,"replacement fresh tokens");
    uint64_t bad=0;
    check(reserve(c,old,sel,DM_INPUT,0,&bad)==DM_STALE&&!bad,"stale selection");
    uint8_t msg[]={0xc0,0};
    check(!capture(c,fresh,42,msg,2),"provisional capture suppressed");
    fresh.published=true;
    check(capture(c,fresh,43,msg,2),"first post-publication data");
    dm_message value{};
    check(fresh.data.pop(value)&&value.sequence==1&&value.ticks==43&&value.length==2,"exact data");
    updated(c,DM_INPUT,L"ExactID",true,false,false,L"");
    check(fresh.terminal.reason==DM_ROUTE_LOST,"disable retires route");
    updated(c,DM_INPUT,L"ExactID",true,true,false,L"");
    auto& again=open(c,*a);
    check(again.presence!=fresh.presence,"enable mints fresh presence");
    added(c,DM_INPUT,L"ExactID",L"duplicate add",true);
    check(again.terminal.reason==DM_ROUTE_LOST,"ambiguous duplicate Add fences route");
    check(!enter(c,DM_INPUT,6),"old epoch ignored");
    check(enter(c,DM_INPUT,7),"current epoch");
    check(!enter(c,DM_INPUT,7)&&!c.valid&&!c.ready,"overlap invalidates, never invent ordering");
    check(c.history_error.domain&&other.terminal.reason==DM_HISTORY_LOST,"observer diagnostic and independent first terminal");
    check(r.terminal.reason==DM_ROUTE_LOST,"first terminal immutable");
}
static void capacity() {
    auto p=std::make_unique<Core>();auto& c=*p;
    added(c,DM_INPUT,L"A",L"A",true);added(c,DM_INPUT,L"B",L"B",true);c.ready=true;
    auto& a=open(c,*find_id(c,DM_INPUT,L"A"));
    auto& b=open(c,*find_id(c,DM_INPUT,L"B"));
    const uint8_t msg[]={0xeF,1,127};
    for(unsigned i=0;i<DataCapacity;i++)check(capture(c,a,100,msg,3),"fill capture ring");
    check(!capture(c,a,101,msg,3)&&a.terminal.reason==DM_OVERLOAD&&a.data.count==0,"overflow clears and fences");
    check(capture(c,b,102,msg,3),"unaffected data route");
    for(unsigned i=0;i<=ControlCapacity;i++)updated(c,DM_INPUT,L"B",false,false,true,std::to_wstring(i));
    check(!c.valid&&c.invalidation&&c.history_error.domain&&b.terminal.reason==DM_HISTORY_LOST,"history capacity fail closed");
    check(a.terminal.reason==DM_OVERLOAD,"overflow first terminal preserved");
    auto q=std::make_unique<Core>();auto& n=*q;
    for(unsigned i=0;i<=DM_MAX_ENDPOINTS;i++)added(n,DM_INPUT,std::to_wstring(i),L"disabled",false);
    check(!n.valid&&n.history_error.domain,"disabled observation capacity explicitly bounded");
    auto t=std::make_unique<Core>();auto& tcore=*t;
    added(tcore,DM_INPUT,L"A",L"A",true);tcore.ready=true;
    auto& id=*find_id(tcore,DM_INPUT,L"A");
    for(unsigned i=0;i<DM_MAX_CONNECTIONS;i++)open(tcore,id,false);
    uint64_t gen=0;auto* obs=observed(tcore,id.key,DM_INPUT);
    check(reserve(tcore,obs->info.presence,obs->info.selection[0],DM_INPUT,0,&gen)==DM_CAPACITY,"bounded reservations");
    auto& dead=tcore.routes[0];auto old=dead.gen;retire(dead,DM_CLOSE);dead={};
    auto& fresh=open(tcore,id,false);check(fresh.gen!=old&&!route(tcore,old),"reuse never aliases old generation");
}
static void gate_model(){
    NativeAccessGate gate;
    std::atomic<bool> entered{false},release{false};
    std::thread callback([&]{
        NativeAccess access(gate);
        entered.store(bool(access));entered.notify_one();
        release.wait(false);
    });
    entered.wait(false);
    gate.seal();
    check(gate.sealed()&&!gate.idle(),"retired gate preserves admitted native access");
    NativeAccess late(gate);
    check(!late,"sealed gate rejects provider access");
    release.store(true);release.notify_one();
    gate.drain();callback.join();
    check(gate.idle()&&!gate.enter(),"drained gate remains sealed");
}
static void activation_retry_model(){
    ActivationRetryBudget budget;
    dm_error error=local_error(DM_FAILED,"server stopping");
    error.domain=DM_DOMAIN_HRESULT;error.code=static_cast<int32_t>(ServerStopping);
    unsigned sum=0;
    for(unsigned delay:ActivationBackoffMs){
        check(budget.next_delay_ms(error)==delay,"only specified backoff");
        sum+=delay;
        dm_error wrong=error;wrong.domain=DM_DOMAIN_ABI;
        check(!budget.next_delay_ms(wrong),"same number in another domain is not retryable");
        wrong=error;wrong.code=static_cast<int32_t>(0x80070005u);
        check(!budget.next_delay_ms(wrong),"access denied is not retryable");
    }
    check(sum==1575&&budget.used==6&&!budget.next_delay_ms(error),"one bounded shared retry budget");
    ActivationRetryBudget next;
    check(next.next_delay_ms(error)==25,"new explicit bootstrap has new budget");
}
int main() {
    topology();capacity();gate_model();activation_retry_model();
    uint8_t out[DM_TEXT]{};uint32_t used=DM_TEXT-3;
    utf8(out,used,L"\U0001f3b5");
    check(used==DM_TEXT-3,"never split UTF-8 scalar");
    used=0;utf8(out,used,L"\U0001f3b5");
    check(used==4&&out[0]==0xf0&&out[3]==0xb5,"UTF-8 supplementary scalar");
    auto e=local_error(DM_FAILED,"closed");e.domain=DM_DOMAIN_HRESULT;e.code=static_cast<int32_t>(0x80000013u);
    check(error_reason(e,DM_OP_SEND)==DM_ROUTE_LOST&&error_reason(e,DM_OP_RECEIVE)==DM_ROUTE_FAILURE,"operation-scoped HRESULT");
    std::cout<<"Windows policy model PASS; assertions="<<assertions<<'\n';
}
