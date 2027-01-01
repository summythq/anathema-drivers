// The part of IOKit, the mbuf KPI and the USB family that AnathemaURE.cpp uses, as a program on any computer, with an
// RTL8153 behind it that can be unplugged, lose its power or stall. tests/run.sh makes each <...> header the driver includes
// this one. Everything runs in one thread: what the kernel does at any time, the test does where it says so.
#pragma once
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

typedef uint8_t UInt8; typedef uint32_t UInt32; typedef int32_t SInt32; typedef int IOReturn; typedef UInt32 IOOptionBits; typedef UInt32 IOMediumType; typedef int kern_return_t;
enum { kIOReturnSuccess, kIOReturnError, kIOReturnUnsupported, kIOReturnUnderrun, kIOReturnIOError, kIOReturnTimeout, kIOReturnAborted, kIOReturnOffline, kIOReturnNotReady, kIOReturnNoDevice, kIOReturnNotResponding, kUSBHostReturnPipeStalled,
       kIOReturnOutputSuccess = 0, kIOReturnOutputStall = 101, kIOReturnOutputDropped = 102 };
enum { kIONetworkLinkValid = 1, kIONetworkLinkActive = 2, kIODirectionInOut = 3, IOPMAckImplied = 0, kIOPMPowerStateVersion1 = 1, kIOPMDeviceUsable = 0x8000, kIOPMPowerOn = 2, MBUF_DONTWAIT = 1, ETHER_CRC_LEN = 4 };
enum { kIOMediumEthernetAuto, kIOMediumEthernet10BaseT, kIOMediumEthernet100BaseTX, kIOMediumEthernet1000BaseT, kIOMediumOptionHalfDuplex = 0x100, kIOMediumOptionFullDuplex = 0x200 };
#define kIONetworkStatsKey "stats"
#define OSReadLittleInt32(b, o) ([](const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }((const uint8_t *)(b) + (o)))
#define OSWriteLittleInt32(b, o, v) ([](void *p, uint32_t x) { memcpy(p, &x, 4); }((uint8_t *)(b) + (o), (uint32_t)(v)))
#define OSSwapLittleToHostInt16(x) ((uint16_t)(x))
#define OSSwapInt32(x) __builtin_bswap32(x)

extern std::string bootArgs; extern bool verbose;
inline void IOLog(const char *f, ...) { if (!verbose) return; va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
inline uint64_t msSlept; inline std::function<void()> whileAsleep;
inline void IOSleep(unsigned ms) { msSlept += ms; if (whileAsleep) whileAsleep(); }
inline void IODelay(unsigned) {}
inline bool PE_parse_boot_argn(const char *k, void *p, int n) { auto i = bootArgs.find(std::string(k) + "="); if (i == bootArgs.npos) return false; uint32_t v = strtoul(bootArgs.c_str() + i + strlen(k) + 1, nullptr, 0); memcpy(p, &v, n); return true; }

struct OSObject {
    static inline int live; int refs = 1; OSObject() { live++; } virtual ~OSObject() { live--; }
    static void *operator new(size_t n) { return calloc(1, n); } static void operator delete(void *p) { ::free(p); }   // the kernel's comes zeroed
    virtual void free() { delete this; } void retain() { assert(refs > 0); refs++; } void release() { assert(refs > 0); if (--refs == 0) free(); } };
#define OSSafeReleaseNULL(x) do { if (x) { (x)->release(); (x) = nullptr; } } while (0)
#define OSDynamicCast(T, x) (dynamic_cast<T *>(x))
#define OSDeclareDefaultStructors(C) public: C() {} private:
#define OSDefineMetaClassAndStructors(C, S)
template <class F, class M> F memberCast(M m) { union { M m; void *p; } u; u.m = m; return (F)u.p; }
#define OSMemberFunctionCast(F, self, m) memberCast<F>(m)
struct IOSimpleLock { bool held; }; inline IOSimpleLock *IOSimpleLockAlloc() { return new IOSimpleLock(); } inline void IOSimpleLockFree(IOSimpleLock *l) { assert(!l->held); delete l; } inline void IOSimpleLockLock(IOSimpleLock *l) { assert(!l->held); l->held = true; } inline void IOSimpleLockUnlock(IOSimpleLock *l) { assert(l->held); l->held = false; }
struct OSMetaClass { static OSObject *allocClassWithName(const char *); };
struct OSString : OSObject { std::string s; static OSString *withCString(const char *c) { auto *o = new OSString; o->s = c; return o; } };
struct OSNumber : OSObject { uint64_t v; static OSNumber *withNumber(uint64_t v, int) { auto *o = new OSNumber; o->v = v; return o; } };
struct OSDictionary : OSObject { std::map<std::string, OSObject *> m; static OSDictionary *withCapacity(unsigned) { return new OSDictionary; }
    static OSDictionary *withDictionary(const OSDictionary *d) { auto *o = new OSDictionary; if (d) for (auto &e : d->m) o->setObject(e.first.c_str(), e.second); return o; }
    bool setObject(const char *k, const OSObject *c) { auto *o = const_cast<OSObject *>(c); o->retain(); auto &e = m[k]; if (e) e->release(); e = o; return true; }
    ~OSDictionary() override { for (auto &e : m) e.second->release(); } };
struct IOPMPowerState { unsigned long v, a, b, c, rest[8]; };
struct IOService : OSObject { OSDictionary *table = nullptr; IOService *provider = nullptr; bool inactive = false; std::map<std::string, uint64_t> num;
    virtual bool init(OSDictionary *d = nullptr) { table = d; if (d) d->retain(); return true; } void free() override { OSSafeReleaseNULL(table); OSObject::free(); }
    virtual bool attach(IOService *p) { provider = p; return true; } virtual void detach(IOService *) { provider = nullptr; } OSDictionary *getPropertyTable() { return table; }
    virtual IOService *probe(IOService *, SInt32 *) { return this; } virtual bool start(IOService *) { return true; } virtual void stop(IOService *) {} virtual bool willTerminate(IOService *, IOOptionBits) { return true; } bool isInactive() const { return inactive; }
    virtual IOReturn registerWithPolicyMaker(IOService *) { return kIOReturnUnsupported; } virtual IOReturn setPowerState(unsigned long, IOService *) { return 0; } IOReturn registerPowerDriver(IOService *, IOPMPowerState *, int) { return 0; } void registerService() {}
    void setProperty(const char *, OSObject *) {} void setProperty(const char *k, bool v) { num[k] = v; } void setProperty(const char *k, unsigned long long v, int) { num[k] = v; } };
struct IOBufferMemoryDescriptor : OSObject { uint8_t *p; static IOBufferMemoryDescriptor *inTaskWithOptions(void *, int, size_t n, int) { auto *o = new IOBufferMemoryDescriptor; o->p = (uint8_t *)malloc(n); return o; } void *getBytesNoCopy() { return p; } void free() override { ::free(p); delete this; } };
inline void *kernel_task;
struct IOEventSource : OSObject { OSObject *owner; bool added; void enable() {} };
struct IOTimerEventSource : IOEventSource { typedef void (*Action)(OSObject *, IOTimerEventSource *); Action act; unsigned due; static IOTimerEventSource *timerEventSource(OSObject *o, Action a) { auto *t = new IOTimerEventSource; t->owner = o; t->act = a; return t; } void setTimeoutMS(unsigned ms) { due = ms; } void cancelTimeout() { due = 0; } };
struct IOInterruptEventSource : IOEventSource { typedef void (*Action)(OSObject *, IOInterruptEventSource *, int); Action act; bool pending; static IOInterruptEventSource *interruptEventSource(OSObject *o, Action a) { auto *t = new IOInterruptEventSource; t->owner = o; t->act = a; return t; } void interruptOccurred(void *, IOService *, int) { pending = true; } };
struct IOWorkLoop : OSObject { static IOWorkLoop *workLoop() { return new IOWorkLoop; } std::vector<IOEventSource *> src; IOReturn addEventSource(IOEventSource *e) { e->retain(); e->added = true; src.push_back(e); return 0; }
    IOReturn removeEventSource(IOEventSource *e) { for (auto i = src.begin(); i != src.end(); ++i) if (*i == e) { src.erase(i); e->added = false; e->release(); return 0; } return 1; } ~IOWorkLoop() override { assert(src.empty()); }
    typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *); IOReturn runAction(Action a, OSObject *o, void *b = nullptr, void *c = nullptr, void *d = nullptr, void *e = nullptr) { return a(o, b, c, d, e); } };

typedef struct Mbuf { std::vector<uint8_t> d; static inline int live; Mbuf() { live++; } ~Mbuf() { live--; } } *mbuf_t; typedef void *ifnet_t;
inline size_t mbuf_pkthdr_len(mbuf_t m) { return m->d.size(); } inline int mbuf_copydata(mbuf_t m, size_t o, size_t n, void *p) { memcpy(p, m->d.data() + o, n); return 0; } inline int mbuf_copyback(mbuf_t m, size_t o, size_t n, const void *p, int) { memcpy(m->d.data() + o, p, n); return 0; }
struct ifnet_stat_increment_param; inline int ifnet_stat_increment_in(ifnet_t, uint32_t, uint32_t, uint32_t) { return 0; }
struct IOEthernetAddress { UInt8 bytes[6]; }; struct IONetworkStats { UInt32 inputPackets, inputErrors, outputPackets, outputErrors, collisions; }; struct IONetworkData { IONetworkStats s; void *getBuffer() { return &s; } };
struct IONetworkMedium : OSObject { IOMediumType t; uint64_t s; static IONetworkMedium *medium(IOMediumType t, uint64_t s) { auto *m = new IONetworkMedium; m->t = t; m->s = s; return m; } static bool addMedium(OSDictionary *d, const IONetworkMedium *m) { return d->setObject(std::to_string(m->t).c_str(), m); } };
struct IONetworkInterface : IOService { enum { kInputOptionQueuePacket = 1 }; IONetworkData data; std::deque<std::vector<uint8_t>> got; IONetworkData *getParameter(const char *) { return &data; } ifnet_t getIfnet() { return nullptr; } UInt32 inputPacket(mbuf_t m, UInt32, IOOptionBits) { got.push_back(m->d); delete m; return 1; } void flushInputQueue() {} };
struct IOEthernetInterface : IONetworkInterface {};
struct IOEthernetController;
struct IOOutputQueue : OSObject { IOEthernetController *c; std::deque<mbuf_t> q; bool running, kicked; unsigned capacity; bool start() { return running = true; } bool stop() { running = false; return true; } UInt32 flush() { for (auto m : q) delete m; q.clear(); return 0; } void setCapacity(unsigned n) { capacity = n; } bool service(int) { kicked = true; return true; } ~IOOutputQueue() override { flush(); } };
struct IOBasicOutputQueue : IOOutputQueue { enum { kServiceAsync = 1 }; };
struct IOGatedOutputQueue : IOBasicOutputQueue { static IOGatedOutputQueue *withTarget(IOEthernetController *c, IOWorkLoop *, int) { auto *q = new IOGatedOutputQueue; q->c = c; return q; } };
struct IOEthernetController : IOService {
    enum { kChecksumFamilyTCPIP = 1, kChecksumIP = 1, kChecksumTCP = 2, kChecksumUDP = 4 }; IOOutputQueue *fq; UInt32 link; IONetworkInterface *ifc; OSDictionary *md;
    virtual bool createWorkLoop() = 0; virtual IOWorkLoop *getWorkLoop() const = 0; virtual IOOutputQueue *createOutputQueue() = 0; virtual bool configureInterface(IONetworkInterface *) { return true; } virtual IOReturn enable(IONetworkInterface *) = 0; virtual IOReturn disable(IONetworkInterface *) = 0; virtual UInt32 outputPacket(mbuf_t, void *) = 0;
    virtual IOReturn getHardwareAddress(IOEthernetAddress *) = 0; virtual IOReturn setPromiscuousMode(bool) = 0; virtual IOReturn setMulticastMode(bool) = 0; virtual IOReturn setMulticastList(IOEthernetAddress *, UInt32) = 0; virtual IOReturn getChecksumSupport(UInt32 *, UInt32, bool) = 0; virtual IOReturn selectMedium(const IONetworkMedium *) = 0; virtual const OSString *newVendorString() const = 0; virtual const OSString *newModelString() const = 0;
    bool start(IOService *p) override { if (!createWorkLoop() || !(fq = createOutputQueue())) return false; registerWithPolicyMaker(p); return true; } void free() override { OSSafeReleaseNULL(fq); OSSafeReleaseNULL(md); IOService::free(); } IOOutputQueue *getOutputQueue() { return fq; }
    bool up;    // the family's own idea of the interface
    bool attachInterface(IONetworkInterface **i, bool) { *i = ifc = new IOEthernetInterface; ifc->retain(); return configureInterface(ifc); } void detachInterface(IONetworkInterface *, bool) { if (up) { disable(ifc); up = false; } OSSafeReleaseNULL(ifc); }
    bool publishMediumDictionary(OSDictionary *d) { d->retain(); md = d; return true; } bool setLinkStatus(UInt32 s, const IONetworkMedium * = nullptr, uint64_t = 0) { link = s; return true; } bool setSelectedMedium(const IONetworkMedium *) { return true; } bool setCurrentMedium(const IONetworkMedium *) { return true; }
    mbuf_t allocatePacket(UInt32 n) { auto *m = new Mbuf; m->d.resize(n); return m; } void freePacket(mbuf_t m) { delete m; } void setChecksumResult(mbuf_t, UInt32, UInt32, UInt32) {} };

// ---- USB: the adapter and its two pipes
typedef void (*IOUSBHostCompletionAction)(void *, void *, IOReturn, uint32_t); struct IOUSBHostCompletion { void *owner; IOUSBHostCompletionAction action; void *parameter; };
namespace StandardUSB { struct DeviceRequest { uint8_t bmRequestType, bRequest; uint16_t wValue, wIndex, wLength; }; struct ConfigurationDescriptor {}; struct InterfaceDescriptor {}; struct Descriptor {}; struct EndpointDescriptor { uint8_t bEndpointAddress, bmAttributes; uint16_t wMaxPacketSize; };
inline const EndpointDescriptor *getNextEndpointDescriptor(const ConfigurationDescriptor *, const InterfaceDescriptor *, const Descriptor *d) { static const EndpointDescriptor e[] = {{0x81, 2, 1024}, {2, 2, 1024}}; return !d ? e : d == (const Descriptor *)e ? e + 1 : nullptr; } }
enum { kDeviceRequestDirectionOut = 0, kDeviceRequestDirectionIn = 0x80, kDeviceRequestTypeVendor = 0x40, kDeviceRequestRecipientDevice = 0 };
struct Chip {       // an RTL8153 as far as the driver asks it
    bool there = true, quiet = false; int dieAt = -1; unsigned requests = 0; std::map<uint32_t, uint32_t> r; uint16_t ocp[0x10000]; std::function<void()> died;
    Chip() { power(); } void power() { r.clear(); memset(ocp, 0, sizeof ocp); at(0xe610) = 0x5c20u << 16; at(0xe004) = 2; at(0xe84c) = 2u << 24; at(0xd000) = 0x684ce000; at(0xd004) = 0x8700; at(0xe908) = 0x13; ocp[0xa420] = 3; at(0xd808, true) = 9u << 16; at(0xe000) = 0x0100; }
    uint32_t &at(uint32_t reg, bool usb = false) { return r[(usb ? 0x10000 : 0) + reg]; } bool running() { return ((at(0xe810) >> 24) & 0x0c) == 0x0c && !(at(0xd808, true) >> 16 & 9); }   // the second: the power cut, off only after the bring-up
    IOReturn request(const StandardUSB::DeviceRequest &q, void *b, uint32_t &done);
};
struct IOUSBHostIOSource : OSObject { enum { kAbortAsynchronous, kAbortSynchronous }; };
struct IOUSBHostPipe : IOUSBHostIOSource { struct Io { IOBufferMemoryDescriptor *md; uint32_t n; IOUSBHostCompletion c; }; std::deque<Io> q; Chip *chip; bool halted, refuses, dead; unsigned clears, ios;
    IOReturn io(IOBufferMemoryDescriptor *m, uint32_t n, IOUSBHostCompletion *c, uint32_t) { ios++; if (dead) return kIOReturnNoDevice; if (halted) return kUSBHostReturnPipeStalled; m->retain(); q.push_back({m, n, *c}); return 0; }
    void finish(IOReturn s, uint32_t n) { Io i = q.front(); q.pop_front(); if (s && s != kIOReturnAborted && s != kIOReturnTimeout) halted = true; i.c.action(i.c.owner, i.c.parameter, s, n); i.md->release(); }
    void all(IOReturn s) { for (size_t n = q.size(); n--;) finish(s, 0); } IOReturn abort(int, IOReturn s) { if (refuses) return kIOReturnNoDevice; all(s); return 0; }
    IOReturn clearStall(bool) { clears++; if (!chip->there || dead) return kIOReturnNotResponding; all(kIOReturnAborted); halted = false; return 0; } };
struct IOUSBHostInterface : IOService { Chip *chip; IOUSBHostPipe *in, *out; IOService *user; bool open(IOService *s) { if (user) return false; user = s; return true; } void close(IOService *s) { assert(user == s); user = nullptr; }
    const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() { static StandardUSB::ConfigurationDescriptor c; return &c; } const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() { static StandardUSB::InterfaceDescriptor i; return &i; }
    IOUSBHostPipe *copyPipe(int a) { auto *p = new IOUSBHostPipe; p->chip = chip; p->retain(); (a & 0x80 ? in : out) = p; return p; } void free() override { OSSafeReleaseNULL(in); OSSafeReleaseNULL(out); IOService::free(); }
    IOReturn deviceRequest(StandardUSB::DeviceRequest &q, void *b, uint32_t &done, uint32_t) { return chip->request(q, b, done); } };
