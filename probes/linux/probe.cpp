// Isolated ALSA sequencer feasibility experiment, not a production backend.
#include <alsa/asoundlib.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <sys/utsname.h>

using Bytes = std::vector<unsigned char>;
using Address = snd_seq_addr_t;
constexpr unsigned Source = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
constexpr unsigned Sink = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
constexpr unsigned Private = SND_SEQ_PORT_CAP_NO_EXPORT;
constexpr unsigned Midi = SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION;
constexpr Address Announce{SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE};

static uint64_t ticks()
{
	timespec t{};
	if (clock_gettime(CLOCK_MONOTONIC, &t) != 0)
		throw std::runtime_error("clock_gettime");
	return uint64_t(t.tv_sec) * 1000000000 + uint64_t(t.tv_nsec);
}

static bool same(Address a, Address b) { return a.client == b.client && a.port == b.port; }
static int key(Address a) { return int(a.client) * 256 + a.port; }

static void require(bool ok, const char *what)
{
	if (!ok) throw std::runtime_error(what);
}
static int checked(int rc, const char *what)
{
	if (rc < 0) throw std::runtime_error(std::string(what) + ": " + snd_strerror(rc));
	return rc;
}
static void result(const char *operation, Address a, Address b, int rc)
{
	printf("native op=%s src=%u:%u dst=%u:%u rc=%d\n", operation,
		a.client, a.port, b.client, b.port, rc);
}
static std::string hex(const Bytes &bytes)
{
	std::string s;
	for (auto b : bytes) {
		char buf[3];
		snprintf(buf, sizeof(buf), "%02X", unsigned(b));
		s += buf;
	}
	return s;
}
// Length/representation checks precede reconstruction; no truncation of
// malformed structured values, no compound/system events or running status.
static Bytes decode(const snd_seq_event_t &e)
{
	if ((e.flags & SND_SEQ_EVENT_LENGTH_MASK) != SND_SEQ_EVENT_LENGTH_FIXED) return {};
	const auto &n = e.data.note;
	const auto &c = e.data.control;
	switch (e.type) {
	case SND_SEQ_EVENT_NOTEOFF:
	case SND_SEQ_EVENT_NOTEON:
	case SND_SEQ_EVENT_KEYPRESS: {
		if (n.channel > 15 || n.note > 127 || n.velocity > 127) return {};
		int status = e.type == SND_SEQ_EVENT_NOTEOFF ? 0x80 :
			e.type == SND_SEQ_EVENT_NOTEON ? 0x90 : 0xA0;
		return {static_cast<unsigned char>(status | n.channel), n.note, n.velocity};
	}
	case SND_SEQ_EVENT_CONTROLLER:
	case SND_SEQ_EVENT_PGMCHANGE:
	case SND_SEQ_EVENT_CHANPRESS:
	case SND_SEQ_EVENT_PITCHBEND: {
		if (c.channel > 15) return {};
		auto ch = c.channel;
		if (e.type == SND_SEQ_EVENT_PITCHBEND) {
			if (c.value < -8192 || c.value > 8191) return {};
			int value = c.value + 8192;
			return {static_cast<unsigned char>(0xE0 | ch), static_cast<unsigned char>(value & 127),
				static_cast<unsigned char>(value >> 7)};
		}
		if (c.value < 0 || c.value > 127) return {};
		auto val = static_cast<unsigned char>(c.value);
		if (e.type == SND_SEQ_EVENT_CONTROLLER) {
			if (c.param > 127) return {};
			return {static_cast<unsigned char>(0xB0 | ch), static_cast<unsigned char>(c.param), val};
		}
		return {static_cast<unsigned char>((e.type == SND_SEQ_EVENT_PGMCHANGE ? 0xC0 : 0xD0) | ch), val};
	}
	default: return {};
	}
}
static int pc(snd_seq_event_t &e, int channel, int program)
{
	if (channel < 0 || channel > 15 || program < 0 || program > 127) return -EINVAL;
	snd_seq_ev_clear(&e);
	snd_seq_ev_set_pgmchange(&e, channel, program);
	return 0;
}

class Handle {
public:
	snd_seq_t *s = nullptr;
	int id = -1;
	Handle() = default;
	Handle(const Handle &) = delete;
	Handle &operator=(const Handle &) = delete;
	~Handle() { if (s) { int rc = snd_seq_close(s); printf("native op=close client=%d rc=%d\n", id, rc); } }
	int open(const char *name)
	{
		int rc = snd_seq_open(&s, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
		printf("native op=open rc=%d\n", rc);
		if (rc < 0) { s = nullptr; return rc; }
		id = checked(snd_seq_client_id(s), "client_id");
		checked(snd_seq_set_client_name(s, name), "set_client_name");
		return rc;
	}
	void close()
	{
		require(s != nullptr, "double handle close");
		auto *h = s; s = nullptr;
		int rc = snd_seq_close(h);
		printf("native op=close client=%d rc=%d\n", id, rc);
		checked(rc, "close");
	}
	Address addr(int port) const { return {static_cast<unsigned char>(id), static_cast<unsigned char>(port)}; }
	Address port(int number, const char *name, unsigned caps, unsigned type = Midi)
	{
		snd_seq_port_info_t *p; snd_seq_port_info_alloca(&p);
		snd_seq_port_info_set_name(p, name);
		snd_seq_port_info_set_capability(p, caps);
		snd_seq_port_info_set_type(p, type);
		snd_seq_port_info_set_midi_channels(p, 16);
		if (number >= 0) {
			snd_seq_port_info_set_port(p, number);
			snd_seq_port_info_set_port_specified(p, 1);
		}
		int rc = snd_seq_create_port(s, p);
		printf("native op=create client=%d requested=%d actual=%d rc=%d caps=%x type=%x\n",
			id, number, snd_seq_port_info_get_port(p), rc, caps, type);
		checked(rc, "create port");
		auto a = addr(snd_seq_port_info_get_port(p));
		require(number < 0 || a.port == number, "specified port not honored");
		return a;
	}
	void change(Address a, const char *name, unsigned caps)
	{
		snd_seq_port_info_t *p; snd_seq_port_info_alloca(&p);
		checked(snd_seq_get_port_info(s, a.port, p), "get own port");
		snd_seq_port_info_set_name(p, name);
		snd_seq_port_info_set_capability(p, caps);
		checked(snd_seq_set_port_info(s, a.port, p), "change port");
		printf("native op=change addr=%u:%u caps=%x\n", a.client, a.port, caps);
	}
	void erase(Address a)
	{
		require(a.client == id, "delete own port only");
		int rc = snd_seq_delete_simple_port(s, a.port);
		result("delete-port", a, a, rc); checked(rc, "delete port");
	}
	int subscription(Address from, Address to, int action, bool exclusive = false)
	{
		snd_seq_port_subscribe_t *p; snd_seq_port_subscribe_alloca(&p);
		snd_seq_port_subscribe_set_sender(p, &from);
		snd_seq_port_subscribe_set_dest(p, &to);
		snd_seq_port_subscribe_set_exclusive(p, exclusive);
		int rc = action == 0 ? snd_seq_get_port_subscription(s, p) :
			action == 1 ? snd_seq_subscribe_port(s, p) : snd_seq_unsubscribe_port(s, p);
		result(action == 0 ? "query-sub" : action == 1 ? (exclusive ? "subscribe-exclusive" : "subscribe") : "unsubscribe", from, to, rc);
		return rc;
	}
	int send(Address from, snd_seq_event_t ev, const Address *direct = nullptr, bool log = true)
	{
		require(from.client == id, "send own port only");
		snd_seq_ev_set_source(&ev, from.port);
		snd_seq_ev_set_direct(&ev);
		if (direct) snd_seq_ev_set_dest(&ev, direct->client, direct->port);
		else snd_seq_ev_set_subs(&ev);
		int rc = snd_seq_event_output_direct(s, &ev);
		if (log) result("send", from, ev.dest, rc);
		return rc;
	}
	// Single owner, nonblocking read. Timestamp before any processing/logging.
	// No event pointer may outlive this callback; variable payloads are ignored.
	int drain(const std::function<void(const snd_seq_event_t &, uint64_t)> &consume)
	{
		for (int n = 0; n < 100000; ++n) {
			snd_seq_event_t *e = nullptr;
			int rc = snd_seq_event_input(s, &e);
			uint64_t t = ticks();
			if (rc == -EAGAIN) return 0;
			if (rc < 0) { printf("native op=receive client=%d rc=%d\n", id, rc); return rc; }
			require(e != nullptr, "null received event");
			consume(*e, t);
		}
		throw std::runtime_error("drain budget exhausted");
	}
};

struct Presence { uint64_t in = 0, out = 0; };
struct Received { uint64_t gen, token, sequence, ns; Bytes bytes; };
struct Connection {
	uint64_t gen, token;
	Address remote, local;
	bool input, live = true;
	unsigned terminals = 0;
	uint64_t sequence = 0;
	std::vector<Received> received;
};

class Observer {
public:
	Handle &h;
	Address control{};
	std::map<int, Presence> inventory;
	std::map<uint64_t, Connection> connections;
	uint64_t nextToken = 0, nextGen = 0;
	bool valid = true;
	unsigned discarded = 0;
	explicit Observer(Handle &handle) : h(handle) {}
	void init()
	{
		control = h.port(0, "DQD control", SND_SEQ_PORT_CAP_WRITE | Private, 0);
		checked(h.subscription(Announce, control, 1), "announce subscribe");
	}
	void terminal(Connection &c, const char *why)
	{
		if (!c.live) return;
		c.live = false; ++c.terminals;
		printf("terminal gen=%llu token=%llu why=%s sequence=%llu\n",
			(unsigned long long)c.gen, (unsigned long long)c.token, why, (unsigned long long)c.sequence);
	}
	void retire(Address a, bool input)
	{
		auto i = inventory.find(key(a));
		if (i == inventory.end()) return;
		auto &t = input ? i->second.in : i->second.out;
		if (!t) return;
		for (auto &[g,c] : connections)
			if (c.token == t) terminal(c, "presence-retired");
		printf("retire addr=%u:%u input=%d token=%llu\n", a.client, a.port, input, (unsigned long long)t);
		t = 0;
	}
	void remove(Address a) { retire(a, true); retire(a, false); inventory.erase(key(a)); }
	void removeClient(unsigned client)
	{
		std::vector<Address> addresses;
		for (auto &[k,p] : inventory)
			if (k / 256 == int(client)) addresses.push_back({static_cast<unsigned char>(client), static_cast<unsigned char>(k % 256)});
		for (auto a : addresses) remove(a);
	}
	void fail(const char *why)
	{
		valid = false;
		for (auto &[g,c] : connections) terminal(c, why);
		inventory.clear();
	}
	void update(Address a, const snd_seq_port_info_t *p)
	{
		unsigned caps = snd_seq_port_info_get_capability(p), type = snd_seq_port_info_get_type(p);
		const char *name = snd_seq_port_info_get_name(p);
		// Log names as bytes, not identity (not necessarily UTF-8).
		Bytes bytes;
		if (name) bytes.assign(name, name + strlen(name));
		printf("inventory addr=%u:%u namehex=%s caps=%x type=%x\n", a.client, a.port, hex(bytes).c_str(), caps, type);
		if (a.client == 0 || a.client == h.id || !(type & SND_SEQ_PORT_TYPE_MIDI_GENERIC)
			|| (caps & SND_SEQ_PORT_CAP_INACTIVE)) { remove(a); return; }
		auto &presence = inventory[key(a)];
		for (bool input : {true, false}) {
			unsigned mask = input ? Source : Sink;
			auto &token = input ? presence.in : presence.out;
			if ((caps & mask) != mask) retire(a, input);
			else if (!token) {
				token = ++nextToken;
				printf("presence addr=%u:%u input=%d token=%llu\n", a.client, a.port, input, (unsigned long long)token);
			}
		}
	}
	void refresh(Address a)
	{
		if (a.client == 0 || a.client == h.id) return;
		snd_seq_port_info_t *p; snd_seq_port_info_alloca(&p);
		int rc = snd_seq_get_any_port_info(h.s, a.client, a.port, p);
		if (rc == -ENOENT || rc == -ENXIO || rc == -EINVAL) { remove(a); return; }
		checked(rc, "get port info");
		update(a, p);
	}
	void scanClient(int id)
	{
		snd_seq_port_info_t *p; snd_seq_port_info_alloca(&p);
		snd_seq_port_info_set_client(p, id);
		snd_seq_port_info_set_port(p, -1);
		int rc;
		while ((rc = snd_seq_query_next_port(h.s, p)) >= 0)
			update({static_cast<unsigned char>(id), static_cast<unsigned char>(snd_seq_port_info_get_port(p))}, p);
		require(rc == -ENOENT || rc == -ENXIO, "query next port unexpected error");
	}
	void snapshot()
	{
		snd_seq_client_info_t *c; snd_seq_client_info_alloca(&c);
		snd_seq_client_info_set_client(c, -1);
		int rc;
		while ((rc = snd_seq_query_next_client(h.s, c)) >= 0) {
			int id = snd_seq_client_info_get_client(c);
			const char *name = snd_seq_client_info_get_name(c);
			Bytes bytes;
			if (name) bytes.assign(name, name + strlen(name));
			printf("client id=%d type=%d namehex=%s\n", id, snd_seq_client_info_get_type(c), hex(bytes).c_str());
			scanClient(id);
		}
		require(rc == -ENOENT, "query next client unexpected error");
	}
	uint64_t token(Address a, bool input) const
	{
		auto it = inventory.find(key(a));
		if (!valid || it == inventory.end()) return 0;
		return input ? it->second.in : it->second.out;
	}
	void ingress(const snd_seq_event_t &e, uint64_t ns)
	{
		if (same(e.source, Announce)) {
			if (e.type == SND_SEQ_EVENT_PORT_SUBSCRIBED || e.type == SND_SEQ_EVENT_PORT_UNSUBSCRIBED) {
				auto a = e.data.connect.sender, b = e.data.connect.dest;
				printf("announce ns=%llu type=%u src=%u:%u dst=%u:%u\n", (unsigned long long)ns, e.type, a.client,a.port,b.client,b.port);
				if (same(a, Announce) && same(b, control) && e.type == SND_SEQ_EVENT_PORT_UNSUBSCRIBED)
					fail("announce-subscription-lost");
				for (auto &[g,c] : connections) {
					bool involves = c.input ? same(b,c.local) : same(a,c.local);
					bool expected = c.input ? same(a,c.remote) : same(b,c.remote);
					if (involves && (!expected || e.type == SND_SEQ_EVENT_PORT_UNSUBSCRIBED))
						terminal(c, expected ? "subscription-lost" : "unexpected-route");
				}
			} else {
				auto a = e.data.addr;
				printf("announce ns=%llu type=%u addr=%u:%u\n", (unsigned long long)ns, e.type,a.client,a.port);
				switch (e.type) {
				case SND_SEQ_EVENT_CLIENT_START: removeClient(a.client); scanClient(a.client); break;
				case SND_SEQ_EVENT_CLIENT_EXIT:
					// A late exit may arrive after a client number was reused.
					// Always retire the old token, then reconcile current state.
					removeClient(a.client); scanClient(a.client); break;
				case SND_SEQ_EVENT_CLIENT_CHANGE: {
					snd_seq_client_info_t *info; snd_seq_client_info_alloca(&info);
					int rc=snd_seq_get_any_client_info(h.s,a.client,info);
					if(rc>=0) {
						const char *name=snd_seq_client_info_get_name(info);
						Bytes bytes; if(name) bytes.assign(name,name+strlen(name));
						printf("client-change id=%u namehex=%s type=%d\n",a.client,hex(bytes).c_str(),snd_seq_client_info_get_type(info));
						scanClient(a.client);
					} else if(rc==-ENOENT||rc==-ENXIO||rc==-EINVAL) removeClient(a.client);
					else checked(rc,"client-change info");
					break;
				}
				case SND_SEQ_EVENT_PORT_START: remove(a); refresh(a); break;
				case SND_SEQ_EVENT_PORT_EXIT: remove(a); refresh(a); break;
				case SND_SEQ_EVENT_PORT_CHANGE: refresh(a); break;
				default: break;
				}
			}
			return;
		}
		for (auto &[g,c] : connections) {
			if (!c.live || !c.input || !same(c.local,e.dest)) continue;
			if (!same(c.remote,e.source)) { terminal(c, "unexpected-source"); return; }
			if (!valid || token(c.remote,true) != c.token) { terminal(c,"stale"); return; }
			auto bytes = decode(e);
			if (bytes.empty()) { ++discarded; return; }
			c.received.push_back({g,c.token,++c.sequence,ns,std::move(bytes)});
			auto &r = c.received.back();
			printf("rx gen=%llu token=%llu seq=%llu ns=%llu src=%u:%u dst=%u:%u bytes=%s\n",
				(unsigned long long)g,(unsigned long long)c.token,(unsigned long long)r.sequence,(unsigned long long)ns,
				e.source.client,e.source.port,e.dest.client,e.dest.port,hex(r.bytes).c_str());
			return;
		}
		++discarded;
		printf("discard ns=%llu src=%u:%u dst=%u:%u type=%u\n",(unsigned long long)ns,e.source.client,e.source.port,e.dest.client,e.dest.port,e.type);
	}
	int drain()
	{
		int rc = h.drain([&](const auto &e,uint64_t ns){ if (valid) ingress(e,ns); });
		if (rc < 0) fail("native-ingress-error");
		return rc;
	}
	Connection *open(Address remote, bool input, uint64_t selected, int local = -1,
		bool exportCaps = false, bool hold = false, const std::function<void()> &afterSubscribe = {})
	{
		if (!hold) checked(drain(),"pre-open drain");
		if (!selected || token(remote,input) != selected) return nullptr;
		unsigned caps = input ? SND_SEQ_PORT_CAP_WRITE : SND_SEQ_PORT_CAP_READ;
		if (exportCaps) caps = input ? Sink : Source;
		Address a = h.port(local, "DQD connection", caps | Private);
		int rc = h.subscription(input?remote:a,input?a:remote,1);
		if (rc < 0) { h.erase(a); return nullptr; }
		if (afterSubscribe) afterSubscribe();
		if (!hold) checked(drain(),"post-open drain");
		if (!valid || token(remote,input) != selected ||
			h.subscription(input?remote:a,input?a:remote,0) < 0) {
			h.erase(a); return nullptr;
		}
		auto g = ++nextGen;
		auto [it, inserted] = connections.emplace(g,Connection{g,selected,remote,a,input,true,0,0,{}});
		require(inserted,"duplicate generation");
		printf("open gen=%llu token=%llu input=%d local=%u:%u remote=%u:%u hold=%d\n",
			(unsigned long long)g,(unsigned long long)selected,input,a.client,a.port,remote.client,remote.port,hold);
		return &it->second;
	}
	int send(Connection &c, int ch, int pgm)
	{
		checked(drain(),"pre-send drain");
		snd_seq_event_t e;
		if (!c.live || c.input || !valid || token(c.remote,false) != c.token) return -ESTALE;
		int rc = pc(e,ch,pgm);
		if (rc < 0) return rc;
		if (h.subscription(c.local,c.remote,0) < 0) { terminal(c,"query-lost"); return -ESTALE; }
		rc = h.send(c.local,e);
		if (rc < 0) terminal(c,"send-error");
		return rc;
	}
	void close(Connection &c)
	{
		terminal(c,"explicit-close");
		// Delete the dedicated port, then drain old queued data before any reuse.
		// No drop_input: would discard announce history for unrelated connections.
		h.erase(c.local);
		checked(drain(),"after close drain");
		require(c.terminals == 1,"exactly one terminal");
	}
};

struct PeerRx { Address from, to; Bytes bytes; };
class Fixture {
public:
	Handle h;
	snd_midi_event_t *coder = nullptr;
	std::vector<PeerRx> received;
	Fixture()
	{
		checked(h.open("DQD virtual peer"),"fixture open");
		checked(snd_seq_set_client_pool_input(h.s,2048),"fixture input pool");
		checked(snd_midi_event_new(32,&coder),"fixture coder");
		snd_midi_event_no_status(coder,1);
		auto control=h.port(0,"fixture announce",SND_SEQ_PORT_CAP_WRITE|Private,0);
		checked(h.subscription(Announce,control,1),"fixture announce");
	}
	~Fixture() { if (coder) snd_midi_event_free(coder); }
	void read()
	{
		checked(h.drain([&](const snd_seq_event_t &e,uint64_t t) {
			if (same(e.source,Announce)) {
				if (e.type == SND_SEQ_EVENT_PORT_SUBSCRIBED || e.type == SND_SEQ_EVENT_PORT_UNSUBSCRIBED)
					printf("peer-notice ns=%llu type=%u src=%u:%u dst=%u:%u\n",(unsigned long long)t,e.type,
						e.data.connect.sender.client,e.data.connect.sender.port,e.data.connect.dest.client,e.data.connect.dest.port);
				return;
			}
			unsigned char bytes[32];
			long n = snd_midi_event_decode(coder,bytes,sizeof(bytes),&e);
			if (n <= 0) return;
			Bytes copy(bytes,bytes+n);
			received.push_back({e.source,e.dest,copy});
			printf("peer-rx ns=%llu src=%u:%u dst=%u:%u bytes=%s\n",
				(unsigned long long)t,e.source.client,e.source.port,e.dest.client,e.dest.port,hex(copy).c_str());
		}),"fixture drain");
	}
	void note(Address a, int value = 65, const Address *direct = nullptr)
	{
		snd_seq_event_t e; snd_seq_ev_clear(&e); snd_seq_ev_set_noteon(&e,0,value,100);
		checked(h.send(a,e,direct),"fixture note");
	}
	void expect(Address dest, Address from, const Bytes &bytes)
	{
		read();
		require(received.size()==1,"fixture expected exactly one MIDI receipt");
		require(same(received[0].to,dest)&&same(received[0].from,from)&&received[0].bytes==bytes,"fixture wrong route/bytes");
		received.clear();
	}
	void nothing()
	{
		read(); require(received.empty(),"fixture unexpected MIDI receipt");
	}
};

static void selftest()
{
	snd_seq_event_t e; snd_seq_ev_clear(&e);
	require(pc(e,0,0)==0 && decode(e)==Bytes({0xC0,0}),"PC min");
	require(pc(e,15,127)==0 && decode(e)==Bytes({0xCF,127}),"PC max");
	for (auto p : {std::pair<int,int>{-1,0},{16,0},{0,-1},{0,128}})
		require(pc(e,p.first,p.second)==-EINVAL,"PC range");
	e.data.control.channel=16; require(decode(e).empty(),"bad channel");
	snd_seq_ev_set_controller(&e,0,128,1); require(decode(e).empty(),"bad controller");
	snd_seq_ev_set_controller(&e,0,1,-1); require(decode(e).empty(),"negative value");
	snd_seq_ev_set_controller(&e,0,1,128); require(decode(e).empty(),"bad value");
	snd_seq_ev_set_pitchbend(&e,0,8192); require(decode(e).empty(),"bad bend upper");
	snd_seq_ev_set_pitchbend(&e,0,-8193); require(decode(e).empty(),"bad bend lower");
	snd_seq_ev_set_noteon(&e,0,128,1); require(decode(e).empty(),"bad note");
	snd_seq_ev_set_noteon(&e,0,1,128); require(decode(e).empty(),"bad velocity");
	snd_seq_ev_set_noteon(&e,15,1,0); require(decode(e)==Bytes({0x9F,1,0}),"zero velocity");
	e.type=SND_SEQ_EVENT_CLOCK; require(decode(e).empty(),"unsupported event");
	printf("PASS selftest (local representation only)\n");
}

static void raw(Fixture &f, Observer &o, Connection &c, Connection &second)
{
	std::vector<Bytes> expected;
	auto send = [&](snd_seq_event_t &e, Bytes bytes) {
		printf("stim index=%zu bytes=%s type=%u\n",expected.size()+1,hex(bytes).c_str(),e.type);
		checked(f.h.send(c.remote,e),"stimulus");
		if (!bytes.empty()) expected.push_back(std::move(bytes));
		// Batch small groups, so the exact bytes test is not an overflow test.
		checked(o.drain(),"stimulus ingress");
	};
	snd_seq_event_t e;
	for (int ch : {0,15}) {
		auto status=[&](int high){return static_cast<unsigned char>(high|ch);};
		snd_seq_ev_clear(&e); snd_seq_ev_set_noteoff(&e,ch,60,39); send(e,{status(0x80),60,39});
		snd_seq_ev_clear(&e); snd_seq_ev_set_noteon(&e,ch,61,99); send(e,{status(0x90),61,99});
		snd_seq_ev_clear(&e); snd_seq_ev_set_noteon(&e,ch,62,0); send(e,{status(0x90),62,0});
		snd_seq_ev_clear(&e); snd_seq_ev_set_keypress(&e,ch,63,77); send(e,{status(0xA0),63,77});
		snd_seq_ev_clear(&e); snd_seq_ev_set_controller(&e,ch,64,127); send(e,{status(0xB0),64,127});
		snd_seq_ev_clear(&e); checked(pc(e,ch,72),"fixture PC"); send(e,{status(0xC0),72});
		snd_seq_ev_clear(&e); snd_seq_ev_set_chanpress(&e,ch,12); send(e,{status(0xD0),12});
		for (auto [bend,lo,hi] : {std::array<int,3>{-8192,0,0},{0,0,64},{8191,127,127},{-1234,46,54},{2345,41,82}}) {
			snd_seq_ev_clear(&e); snd_seq_ev_set_pitchbend(&e,ch,bend);
			send(e,{status(0xE0),static_cast<unsigned char>(lo),static_cast<unsigned char>(hi)});
		}
		snd_seq_ev_clear(&e); e.type=SND_SEQ_EVENT_CLOCK; send(e,{});
		// Structured malformed data. Kernel may reject or normalize on some paths;
		// on the tested legacy fixture path expect it is preserved then rejected.
		snd_seq_ev_clear(&e); snd_seq_ev_set_controller(&e,ch,128,1); send(e,{});
	}
	snd_seq_ev_clear(&e); snd_seq_ev_set_noteon(&e,0,70,99);
	for(int n=0;n<20;++n) {
		printf("stim index=%zu bytes=904663 type=%u\n",expected.size()+1,e.type);
		checked(f.h.send(c.remote,e),"burst");
		expected.push_back({0x90,70,99});
	}
	checked(o.drain(),"burst ingress");
	for (Connection *conn : {&c,&second}) {
		require(conn->received.size()==expected.size(),"raw count");
		uint64_t last=0;
		for(size_t i=0;i<expected.size();++i) {
			const auto &r=conn->received[i];
			require(r.bytes==expected[i] && r.gen==conn->gen && r.token==conn->token && r.sequence==i+1 && r.ns>=last,"raw bytes/order/timestamp");
			last=r.ns;
		}
	}
	printf("PASS P2-T3 counts=%zu per connection CLOCK_MONOTONIC ns\n",expected.size());
}

static void workerStop(Fixture &f, Address remote, bool active)
{
	// Dedicated handle to explore lifetime separation. Main owns it until all
	// setup completes; worker owns it until join. No trace/console on worker.
	Handle h;
	checked(h.open("DQD lifetime worker"),"worker open");
	Address p=h.port(0,"private receive",SND_SEQ_PORT_CAP_WRITE|Private);
	checked(h.subscription(remote,p,1),"worker subscribe");
	checked(h.drain([](const auto &,uint64_t){}),"worker initial drain");
	int wake[2]; require(pipe(wake)==0,"pipe");
	int n=checked(snd_seq_poll_descriptors_count(h.s,POLLIN),"poll count");
	require(n>0,"no sequencer poll descriptors");
	std::vector<pollfd> pfds(size_t(n)+1);
	require(snd_seq_poll_descriptors(h.s,pfds.data(),unsigned(n),POLLIN)==n,"poll descriptors");
	pfds[n]={wake[0],POLLIN,0};
	std::atomic<bool> started{false};
	std::atomic<unsigned> count{0};
	std::atomic<int> error{0};
	std::thread worker([&] {
		started=true;
		for (;;) {
			int pending=snd_seq_event_input_pending(h.s,0);
			if(pending<0){error=pending;return;}
			int rc=poll(pfds.data(),pfds.size(),pending>0?0:-1);
			if (rc<0) { if(errno==EINTR)continue; error=-errno; return; }
			if (pfds[n].revents) return;
			unsigned short revents=0;
			rc=snd_seq_poll_descriptors_revents(h.s,pfds.data(),unsigned(n),&revents);
			if (rc<0 || (revents&(POLLERR|POLLHUP|POLLNVAL))) { error=rc<0?rc:-EIO; return; }
			// Bound each batch to give wake FD a chance under sustained traffic.
			for (int i=0;i<32;++i) {
				snd_seq_event_t *e=nullptr;
				rc=snd_seq_event_input(h.s,&e);
				if(rc==-EAGAIN)break;
				if(rc<0){error=rc;return;}
				if(e && same(e->source,remote) && same(e->dest,p) && !decode(*e).empty()) ++count;
			}
			// If libasound prefetched more events, the next iteration polls
			// with timeout zero so it still checks the stop FD.
		}
	});
	while(!started) std::this_thread::yield();
	int stimulusRc=0;
	if(active) {
		snd_seq_event_t e; snd_seq_ev_clear(&e); snd_seq_ev_set_noteon(&e,0,64,99);
		stimulusRc=f.h.send(remote,e);
		auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
		while(!count && !error && std::chrono::steady_clock::now()<end) std::this_thread::yield();
		// Additional traffic pending at stop.
		if(stimulusRc>=0) stimulusRc=f.h.send(remote,e);
	}
	unsigned char b=1;
	ssize_t w=write(wake[1],&b,1);
	worker.join();
	int cr=close(wake[0]), cw=close(wake[1]);
	checked(h.subscription(remote,p,2),"worker unsubscribe");
	h.erase(p); h.close();
	require(w==1&&cr==0&&cw==0&&error==0&&stimulusRc>=0&&(!active||count>0),"worker stop/wake");
	printf("worker-stop active=%d received=%u error=%d\n",active,count.load(),error.load());
}

// Raw diagnostic: isolate the local-address FIFO experiment from the
// stateful observer. These records are not application delivery.
static void localReuse(Fixture &f, Address remote)
{
	Handle h; checked(h.open("DQD local reuse diagnostic"),"reuse handle");
	Address local=h.port(42,"old",SND_SEQ_PORT_CAP_WRITE|Private);
	checked(h.subscription(remote,local,1),"old local subscribe");
	checked(h.drain([](const auto &,uint64_t){}),"initial local drain");
	f.note(remote,79);
	h.erase(local);
	Address replacement=h.port(42,"new",SND_SEQ_PORT_CAP_WRITE|Private);
	checked(h.subscription(remote,replacement,1),"new local subscribe");
	f.note(remote,80);
	std::vector<Bytes> data;
	checked(h.drain([&](const auto &e,uint64_t ns){
		if(same(e.source,remote)&&same(e.dest,replacement)) {
			auto bytes=decode(e); if(bytes.empty())return;
			printf("local-reuse-raw ns=%llu bytes=%s\n",(unsigned long long)ns,hex(bytes).c_str());
			data.push_back(bytes);
		}
	}),"local reuse raw input");
	require(data==std::vector<Bytes>{{0x90,80,100}}||
		data==std::vector<Bytes>{{0x90,79,100},{0x90,80,100}},"unexpected reuse data");
	printf("local-reuse old-event-persisted=%d (no drain between delete/recreate)\n",data.size()==2);
	h.close();
}

// Interleaved native sends versus deletion/recreation. Exactly one owner per
// handle; writes on the sender thread, fixture deletion on main. The first
// batch bounds FIFO consumption. After deletion returns, drain all A receipts
// before creating B so old queued A data cannot be mistaken for B delivery.
static void concurrentReuse(Fixture &f)
{
	Handle h; checked(h.open("DQD concurrent sender"),"concurrent handle");
	Address local=h.port(0,"sender",SND_SEQ_PORT_CAP_READ|Private);
	Address peer=f.h.port(24,"concurrent A",Sink);
	checked(h.subscription(local,peer,1),"concurrent subscribe");
	std::atomic<unsigned> phase{0}, first{0}, second{0};
	std::atomic<int> firstError{0};
	snd_seq_event_t e; checked(pc(e,0,44),"concurrent diagnostic PC");
	std::thread writer([&]{
		for (unsigned i=0;i<64;++i) {
			int rc=h.send(local,e,nullptr,false);
			if(rc<0&&!firstError)firstError=rc;
			++first;
			if(i==0) while(phase.load()==0)std::this_thread::yield();
		}
		while(phase.load()==1)std::this_thread::yield();
		if(phase.load()==2)
			for(unsigned i=0;i<16;++i) {
				int rc=h.send(local,e,nullptr,false);
				if(rc<0&&!firstError)firstError=rc;
				++second;
			}
	});
	try {
		while(!first)std::this_thread::yield();
		phase=1;
		f.h.erase(peer);
		// No peer exists now; completed deletion removed its subscription.
		f.read();
		printf("concurrent pre-recreation peer-receipts=%zu\n",f.received.size());
		for(const auto &r:f.received)
			require(same(r.from,local)&&same(r.to,peer)&&r.bytes==Bytes({0xC0,44}),"concurrent A receipt mismatch");
		f.received.clear();
		peer=f.h.port(24,"concurrent B",Sink);
		phase=2;
	} catch(...) { phase=3; writer.join(); throw; }
	writer.join();
	require(first==64&&second==16,"concurrent send count");
	printf("concurrent attempts-before/during=%u after-recreate=%u first-native-error=%d\n",
		first.load(),second.load(),firstError.load());
	f.nothing();
	require(h.subscription(local,peer,0)<0,"concurrent old subscription survived");
	f.h.erase(peer); h.close();
	printf("PASS concurrent deletion/reuse trial; precise syscall overlap not established\n");
}

static void suite(Handle &h)
{
	Fixture f;
	// Same name and identity deliberately unrelated; fixture has separate handle.
	Address a=f.h.port(20,"same name",Source|Sink);
	Address b=f.h.port(21,"same name",Source|Sink);
	Address unrelated=f.h.port(22,"not MIDI",Source|Sink,0);
	Observer o(h);
	o.init();
	o.snapshot();
	auto oldStartup=o.token(a,true);
	require(oldStartup && o.token(a,false) && o.token(b,true),"snapshot fixture missing");
	// Mutate after enumeration but before processing initial announcements.
	f.h.erase(a); a=f.h.port(20,"same name",Source|Sink);
	checked(o.drain(),"startup reconciliation");
	require(o.token(a,true)!=oldStartup&&o.token(a,true)&&o.token(a,false),"startup incarnation not retired");
	require(!o.token(unrelated,true)&&!o.token(Announce,true)&&!o.token(o.control,true),"control/non-MIDI filtered");
	auto ai=o.token(a,true), ao=o.token(a,false), bi=o.token(b,true), bo=o.token(b,false);
	require(ai!=bi&&ao!=bo,"duplicate selection token");
	f.h.change(b,"renamed",Source|Sink);
	checked(o.drain(),"rename");
	require(o.token(b,true)==bi&&o.token(b,false)==bo,"rename churn");
	f.h.change(b,"renamed",Source);
	checked(o.drain(),"capability change");
	require(o.token(b,true)==bi&&!o.token(b,false),"direction eligibility");
	f.h.change(b,"same name",Source|Sink);
	checked(o.drain(),"capability restore");
	require(o.token(b,true)==bi&&o.token(b,false)&&o.token(b,false)!=bo,"direction restoration token");
	bo=o.token(b,false);
	checked(snd_seq_set_client_name(f.h.s,"DQD renamed peer"),"client rename");
	checked(o.drain(),"client rename");
	require(o.token(a,true)==ai&&o.token(b,false)==bo,"client metadata churn");
	{
		Handle ch; checked(ch.open("DQD client lifecycle"),"client open");
		auto p=ch.port(30,"client lifecycle",Source);
		checked(o.drain(),"client start");
		auto old=o.token(p,true); require(old,"client start token");
		ch.close(); checked(o.drain(),"client exit");
		require(!o.token(p,true),"client exit token");
		checked(ch.open("DQD client replacement"),"client reopen");
		auto copy=ch.port(30,"client lifecycle",Source);
		checked(o.drain(),"client replacement");
		require(o.token(copy,true)&&o.token(copy,true)!=old,"client replacement token");
		printf("client-address-reuse=%d old=%u:%u new=%u:%u\n",same(p,copy),p.client,p.port,copy.client,copy.port);
		ch.close(); checked(o.drain(),"client replacement exit");
	}
	printf("PASS P2-T2 startup/rename/direction/reuse\n");

	Connection *in=o.open(a,true,ai), *in2=o.open(a,true,ai), *other=o.open(b,true,bi), *out=o.open(a,false,ao);
	require(in&&in2&&other&&out,"initial opens");
	f.nothing();
	raw(f,o,*in,*in2);
	require(other->received.empty(),"unrelated input receipt");
	f.note(b); checked(o.drain(),"other input");
	require(other->received.size()==1,"other independent source");
	// Verify exact PC bytes with independent ALSA coder/peer, not probe decoder.
	checked(o.send(*out,0,0),"PC 00"); f.expect(a,out->local,{0xC0,0});
	checked(o.send(*out,15,127),"PC 7f"); f.expect(a,out->local,{0xCF,127});
	for (auto p : {std::pair<int,int>{-1,0},{16,0},{0,-1},{0,128}})
		require(o.send(*out,p.first,p.second)==-EINVAL,"invalid PC not rejected");
	require(o.send(*in,0,1)==-ESTALE,"input cannot send");
	f.nothing();
	printf("PASS P2-T4 exact independent output\n");

	// T5: fully establish subscriptions, then intentionally leave ingress
	// suspended across synchronous native delete and exact address recreation.
	printf("FAULT hold-ingress existing-subscription\n");
	f.h.erase(a); a=f.h.port(20,"replacement",Source|Sink);
	require(o.token(a,true)==ai&&o.token(a,false)==ao,"hold not effective");
	require(h.subscription(out->local,a,0)<0&&h.subscription(a,in->local,0)<0&&h.subscription(a,in2->local,0)<0,"old subscription survived replacement");
	snd_seq_event_t e; checked(pc(e,0,42),"diagnostic PC");
	int sendRc=h.send(out->local,e);
	printf("existing-subscription raw-send rc=%d (diagnostic bypass, not guarded success)\n",sendRc);
	f.nothing();
	f.note(a,71);
	// Hold topology application but inspect queued data for old input ports
	// directly before release; preserve order by copying fixed records.
	std::vector<std::pair<snd_seq_event_t,uint64_t>> held;
	checked(h.drain([&](const auto &ev,uint64_t ns){
		if (!same(ev.source,Announce) && same(ev.source,a) &&
			(same(ev.dest,in->local)||same(ev.dest,in2->local)))
			throw std::runtime_error("existing input routed replacement");
		if ((ev.flags&SND_SEQ_EVENT_LENGTH_MASK)==SND_SEQ_EVENT_LENGTH_FIXED) held.emplace_back(ev,ns);
	}),"hold capture");
	// A stale NEW open (not existing retargeting). Explicit diagnostic bypass
	// of pre/post drain to characterize the residual unobserved race.
	Connection *stale=o.open(a,false,ao,-1,false,true);
	require(stale,"stale native subscribe unexpectedly failed");
	checked(h.send(stale->local,e),"stale new subscription PC");
	f.expect(a,stale->local,{0xC0,42});
	printf("LIMITATION P2-T5 stale new subscribe routed replacement\n");
	for(auto &item:held) if(o.valid) o.ingress(item.first,item.second);
	checked(o.drain(),"release ingress");
	require(!in->live&&!in2->live&&!out->live&&!stale->live,"retire old connections");
	require(o.token(a,true)&&o.token(a,true)!=ai&&o.token(a,false)&&o.token(a,false)!=ao,"replacement tokens");
	require(!o.open(a,true,ai)&&!o.open(a,false,ao)&&o.send(*out,0,1)==-ESTALE,"stale guard");
	require(other->live&&o.token(b,true)==bi,"unrelated presence/connection lost");
	f.note(b,72); checked(o.drain(),"unaffected input");
	require(other->received.size()==2,"unaffected input stalled");
	o.close(*in);o.close(*in2);o.close(*out);o.close(*stale);
	ai=o.token(a,true);ao=o.token(a,false);
	Connection *fresh=o.open(a,true,ai);
	require(fresh,"fresh selection"); f.note(a,73); checked(o.drain(),"fresh input");
	require(fresh->received.size()==1&&fresh->received[0].bytes==Bytes({0x90,73,100}),"fresh input");
	Connection *newOut=o.open(a,false,ao);
	require(newOut,"fresh output selection");
	checked(o.send(*newOut,0,43),"fresh output PC"); f.expect(a,newOut->local,{0xC0,43});
	o.close(*newOut);
	// Post-subscribe guard: deliberate removal after native success, before publish.
	Connection *rejected=o.open(a,false,ao,-1,false,false,[&]{
		f.h.erase(a); a=f.h.port(20,"replacement again",Source|Sink);
	});
	require(!rejected&&!fresh->live,"post-subscribe observed guard");
	o.close(*fresh);
	printf("PASS P2-T5 completed deletion/reuse and local guards; natural syscall overlap untested\n");

	// T6: subscription permissions and independent loss, using a separate
	// experimental local port WITH SUBS_READ so the remote owner may disconnect.
	ao=o.token(a,false);
	Connection *exported=o.open(a,false,ao,-1,true);
	require(exported,"experimental export-capable open");
	Handle third; checked(third.open("DQD third party"),"third open");
	auto thirdSink=third.port(10,"third sink",Sink);
	// Third party is neither endpoint when asking to connect probe to b.
	require(third.subscription(exported->local,b,1)<0,"NO_EXPORT third party allowed");
	// Remote owner CAN add itself despite NO_EXPORT when local permits it.
	int extra=f.h.subscription(exported->local,b,1);
	require(extra>=0,"endpoint addition unexpectedly denied");
	checked(o.drain(),"extra route notice");
	require(!exported->live,"unexpected extra route not terminal");
	o.close(*exported);
	Connection *remoteLoss=o.open(a,false,ao,-1,true);
	require(remoteLoss,"remote loss connection");
	checked(f.h.subscription(remoteLoss->local,a,2),"remote unsubscribe");
	require(h.subscription(remoteLoss->local,a,0)<0,"subscription query still present");
	int noSub=h.send(remoteLoss->local,e);
	printf("no-subscriber raw-send rc=%d\n",noSub);
	f.nothing(); checked(o.drain(),"unsubscribe notice");
	require(!remoteLoss->live&&o.token(a,false)==ao&&other->live,"subscription loss must be local");
	require(o.send(*remoteLoss,0,1)==-ESTALE,"lost PC not rejected");
	o.close(*remoteLoss);
	Connection *privateOut=o.open(a,false,ao);
	require(privateOut,"private output");
	require(f.h.subscription(privateOut->local,b,1)<0,"remote added private output route");
	require(f.h.subscription(privateOut->local,a,2)<0,"remote disconnected private route despite missing SUBS_READ");
	require(h.subscription(privateOut->local,a,0)>=0,"permission denial changed intended route");
	require(third.subscription(privateOut->local,thirdSink,1)<0,"third added private output route");
	// Characterize both-endpoint exclusivity: it would unnecessarily block
	// another legitimate writer to the same remote sink.
	Address exclusive=h.port(-1,"exclusive experiment",SND_SEQ_PORT_CAP_READ|Private);
	int ex=h.subscription(exclusive,a,1,true);
	require(ex<0,"exclusive unexpectedly allowed with existing writer");
	h.erase(exclusive);
	Address missing=f.h.addr(90);
	require(h.subscription(privateOut->local,missing,1)<0,"missing port accepted");
	require(h.subscription(privateOut->local,unrelated,1)>=0,"type is eligibility, not permission"); // own diagnostic
	checked(o.drain(),"unexpected own route");
	require(!privateOut->live,"extra route not retired");
	o.close(*privateOut);
	// A source with no WRITE/SUBS_WRITE cannot be opened as a remote sink.
	auto denied=f.h.port(23,"source only",Source);
	auto local=h.port(-1,"denied experiment",SND_SEQ_PORT_CAP_READ|Private);
	require(h.subscription(local,denied,1)<0,"denied remote sink accepted");
	h.erase(local);
	// Unsolicited direct event from wrong sender to otherwise-private input.
	f.note(a,74,&other->local);
	checked(o.drain(),"unexpected input");
	require(!other->live,"unexpected sender not detected");
	o.close(*other); third.close();
	f.nothing();
	printf("PASS P2-T6 permissions, extra-route/source and local loss\n");

	// T7: queue a message before close; explicitly reuse the identical local
	// port after terminal + deletion + drain. Include separate same-source
	// stable input throughout 100 close/reopen cycles.
	Connection *stable=o.open(b,true,bi);
	require(stable,"stable input");
	for(int i=0;i<100;++i) {
		Connection *c=o.open(b,true,bi,42);
		require(c,"cycle open");
		f.note(b,75); checked(o.drain(),"cycle receive");
		require(c->received.size()==1&&c->received[0].sequence==1,"cycle receive");
		f.note(b,76); // queued for old local address; no ingress yet.
		o.close(*c);
		require(c->received.size()==1,"queued old event delivered after terminal");
		Connection *next=o.open(b,true,bi,42);
		require(next&&next->gen!=c->gen&&same(next->local,c->local),"local address reuse");
		require(next->received.empty(),"old FIFO event reached new generation");
		f.note(b,77); checked(o.drain(),"new cycle receive");
		require(next->received.size()==1&&next->received[0].bytes==Bytes({0x90,77,100}),"new cycle data");
		o.close(*next);
		f.nothing();
	}
	require(stable->received.size()==300,"stable input missed cycle data");
	Connection *independent=o.open(b,false,bo);
	require(independent,"independent output");
	o.close(*independent); f.note(b,78); checked(o.drain(),"input after output close");
	require(stable->received.size()==301,"input closed with output");
	o.close(*stable);
	localReuse(f,b);
	concurrentReuse(f);
	workerStop(f,b,false); workerStop(f,b,true);
	checked(o.drain(),"worker lifecycle announcements");
	printf("PASS P2-T7 100 cycles (200 opens) + wake/join; shared FIFO drain, dedicated worker handle\n");

	// T8 last: intentionally overrun the shared ingress FIFO while topology
	// and receive data can coexist. Do not fake a native -ENOSPC result.
	Connection *overflow=o.open(b,true,bi), *overflowOut=o.open(b,false,bo);
	require(overflow&&overflowOut,"overflow opens");
	int pool=snd_seq_set_client_pool_input(h.s,32);
	printf("native op=set-input-pool rc=%d\n",pool);
	if(pool>=0) {
		snd_seq_ev_clear(&e); snd_seq_ev_set_noteon(&e,0,60,100);
		int failures=0, firstError=0;
		for(int i=0;i<4096;++i) {
			int rc=f.h.send(b,e,nullptr,false);
			if(rc<0){++failures;if(!firstError)firstError=rc;}
		}
		printf("overflow stimulus attempts=4096 sender-errors=%d first-error=%d\n",failures,firstError);
		int rc=o.drain();
		printf("overflow receive rc=%d valid=%d\n",rc,o.valid);
		if(rc==-ENOSPC) {
			require(!o.valid&&!overflow->live&&!overflowOut->live&&o.inventory.empty(),"overflow didn't invalidate");
			printf("PASS P2-T8 actual ENOSPC and fail-closed\n");
		} else {
			printf("UNEXERCISED actual ENOSPC; injecting local loss guard\n");
			o.fail("injected-loss");
		}
	} else {
		printf("UNEXERCISED pool resize denied; injecting local loss guard\n"); o.fail("injected-loss");
	}
	require(!o.valid&&!overflow->live&&!overflowOut->live&&o.inventory.empty(),"loss guard");
	require(!o.open(b,true,bi)&&o.send(*overflowOut,0,1)==-ESTALE,"post-loss operation");
	// Context disposal, no reuse/reconciliation after fatal loss.
	for(const auto &[g,c]:o.connections) require(!c.live&&c.terminals==1,"terminal invariant");
	h.close(); f.h.close();
	printf("PASS P2 suite assertions; see LIMITATION/UNEXERCISED lines for evidence gaps\n");
}

int main(int argc,char **argv)
{
	try {
		if(argc!=2) { fprintf(stderr,"usage: probe selftest|suite|smoke\n"); return 2; }
		std::string mode=argv[1];
		utsname u{}; require(uname(&u)==0,"uname");
		printf("host kernel=%s machine=%s alsa=%s clock=CLOCK_MONOTONIC_ns\n",
			u.release,u.machine,snd_asoundlib_version());
		selftest();
		if(mode=="selftest") return 0;
		require(mode=="suite"||mode=="smoke","unknown mode");
		Handle h;
		int rc=h.open("DQD P2 probe");
		if(rc<0) {
			printf("UNAVAILABLE sequencer rc=%d detail=%s; no native MIDI I/O executed\n",rc,snd_strerror(rc));
			return 77;
		}
		if(mode=="suite") suite(h);
		else {
			Observer o(h); o.init();o.snapshot();checked(o.drain(),"startup drain");
			size_t inputs=0,outputs=0;
			for(const auto &[k,p]:o.inventory){inputs+=p.in!=0;outputs+=p.out!=0;}
			printf("AVAILABLE inputs=%zu outputs=%zu\n",inputs,outputs);
			h.close(); printf("PASS P2-T1 smoke only\n");
		}
		return 0;
	} catch(const std::exception &e) {
		fprintf(stderr,"FAIL %s\n",e.what()); return 1;
	}
}
