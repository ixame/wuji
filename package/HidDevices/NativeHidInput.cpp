// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji's HID devices in one object: UniXNU-sheng's NativeHidInput (keyboard, buttons, touch; compiled unchanged from its pinned
// clone, build-wuji-hid-input.py passes its path) and the motion devices below. They share the object because
// build-wuji-legacy-display-27.py binds the original IOHIDDevice to the vtables of exactly one, and starts its static initializer
// (_GLOBAL__sub_I_NativeHidInput.cpp, named after this file) once IOHIDFamily is loaded.
#include WUJI_SHENG_HID_INPUT
#include <mach/mach_time.h>
#include "../WujiSensors.h"
#include "../WujiSensorsCore.h"

// Seven devices fed by the sensor DSP (WujiSensors.c). Each is a plain HID descriptor; the original IOHIDEventDriver turns its reports
// into the events CoreMotion (24A446) asks for. What CoreMotion opens, from its CLIoHidInterface calls:
//   accelerometer  0xff00, 3     accelerometer events (type 13), x y z in g in Apple's frame: flat and face up is z = -1. An iPad's
//                                orientation is worked out from it in software (CLOrientationNotifier::startDetection).
//   orientation    0x20, 0x8a    orientation events (type 10) with a device orientation usage 0x64..0x6a of Apple's motion page, for
//                                the models whose always-on processor works it out. backboardd's Magic Keyboard filter reads it too.
//                                The event needs a child vendor event 0xff15, 2 with a 64-bit time, later than the last one, or
//                                CoreMotion drops it ("Skipping stale orientation"): the Message collection makes that child.
// The event driver reports an orientation when its bit goes from 0 to 1. There are two sets of the seven bits, used in turn, so that
// the same orientation can be sent again without a report in between that clears it.
static const unsigned char orientationDescriptor[]={
    0x05,0x20,0x09,0x8a,0xa1,0x01,0x85,0x01,
    0x06,0x0c,0xff,                       // Apple vendor, motion: 0x64 ambiguous, then UIDeviceOrientation 1..6
    0x15,0x00,0x25,0x01,0x75,0x01,
    0x19,0x64,0x29,0x6a,0x95,0x07,0x81,0x02,0x95,0x01,0x81,0x03,
    0x19,0x64,0x29,0x6a,0x95,0x07,0x81,0x02,0x95,0x01,0x81,0x03,
    0x06,0x00,0xff,0x09,0x23,0xa1,0x00,   // Apple vendor, Message
    0x06,0x15,0xff,0x09,0x02,0x26,0xff,0x00,0x75,0x08,0x95,0x08,0x82,0x02,0x01,0xc0,0xc0
};
// The report interval in microseconds (feature report 3), which the event driver sets when a client asks for a rate.
#define INTERVAL_FEATURE 0x05,0x20,0x85,0x03,0x0a,0x0e,0x03,0x15,0x00,0x27,0xff,0xff,0xff,0x7f,0x55,0x00,0x75,0x20,0x95,0x01,0xb1,0x02
// Three 32-bit fields, +-2100000 with the exponent -3.
#define THREE_AXES 0x17,0xe0,0xf4,0xdf,0xff,0x27,0x20,0x0b,0x20,0x00,0x55,0x0d,0x75,0x20,0x95,0x03,0x81,0x02
// The user-space event driver (AppleUserHIDDrivers.dext) matches a list of usages that has neither of Apple's two below, so each of
// these descriptors opens with an empty collection of Apple's usage (the primary usage, which the clients look for) and has its data
// in a second one that the driver does match.
static const unsigned char accelDescriptor[]={
    0x06,0x00,0xff,0x09,0x03,0xa1,0x01,0x85,0x02,0x75,0x08,0x95,0x01,0x81,0x03,0xc0,
    0x05,0x20,0x09,0x73,0xa1,0x01,0x85,0x01,                  // sensor page: 3D accelerometer
    0x0a,0x53,0x04,0x0a,0x54,0x04,0x0a,0x55,0x04,             // acceleration axis X, Y, Z
    0x16,0x00,0x80,0x26,0xff,0x7f,0x55,0x0d,0x75,0x10,0x95,0x03,0x81,0x02,       // 16 bits each, exponent -3: 1/1000 g
    INTERVAL_FEATURE,0xc0
};
//   gyroscope      0xff00, 9     gyroscope events (type 20), x y z in degrees per second, right-handed as Android's
//   compass        0xff00, 0xa   compass events (type 21), x y z in uT
static const unsigned char gyroDescriptor[]={
    0x06,0x00,0xff,0x09,0x09,0xa1,0x01,0x85,0x02,0x75,0x08,0x95,0x01,0x81,0x03,0xc0,
    0x05,0x20,0x09,0x73,0xa1,0x01,0x85,0x01,
    0x0a,0x57,0x04,0x0a,0x58,0x04,0x0a,0x59,0x04,THREE_AXES,INTERVAL_FEATURE,0xc0   // angular velocity X, Y, Z axis
};
static const unsigned char compassDescriptor[]={
    0x06,0x00,0xff,0x09,0x0a,0xa1,0x01,0x85,0x02,0x75,0x08,0x95,0x01,0x81,0x03,0xc0,
    0x05,0x20,0x09,0x73,0xa1,0x01,0x85,0x01,
    0x0a,0x85,0x04,0x0a,0x86,0x04,0x0a,0x87,0x04,THREE_AXES,INTERVAL_FEATURE,0xc0   // magnetic flux X, Y, Z axis
};
//   cover          0x0b, 1       keyboard events 0xff09, 1 (Apple's Smart Cover page, hall sensor 1), down while the magnet is there. The
//                                event driver knows no key of that page, so the descriptor has one it takes, an unassigned one of the
//                                telephony page; cover:: below gives it Apple's usage in the events and translates it when backboardd
//                                asks the service for the key's state, which is how it finds out that the sensor exists.
enum : uint16_t {kCoverPage=0xff09,kCoverUsage=1,kStandInPage=0x0b,kStandInUsage=0x7f};
static const unsigned char coverDescriptor[]={
    0x05,0x0b,0x09,0x01,0xa1,0x01,0x85,0x01,
    0x09,kStandInUsage,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x01,0x81,0x02,0x75,0x07,0x95,0x01,0x81,0x03,0xc0
};
//   fused motion   0xff0c, 5     a vendor event (0xff0c, 5) with the report CoreMotion reads in
//                                CLSensorFusionServiceSPU::populateDeviceMotion: FusedMotion below. Where Apple's sensor processor
//                                works out attitude, rotation rate and user acceleration, here the DSP does.
static const unsigned char fusionDescriptor[]={
    0x06,0x0c,0xff,0x09,0x05,0xa1,0x01,0x85,0x02,0x75,0x08,0x95,0x01,0x81,0x03,0xc0,
    0x06,0x00,0xff,0x09,0x23,0xa1,0x01,0x85,0x01,             // Apple vendor, Message
    0x06,0x0c,0xff,0x09,0x05,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,60,0x82,0x02,0x01,0xc0,
    0x05,0x20,0x09,0x73,0xa1,0x01,INTERVAL_FEATURE,0xc0       // not in the vendor collection: the driver would take it for vendor data
};
struct __attribute__((packed)) FusedMotion {
    uint8_t type;             // 3: 60 bytes, without a magnetic field
    uint16_t status;          // 0x100: the fusion has its attitude; without it CMMotionManager drops the sample
    uint8_t pad;
    uint64_t time;
    uint32_t attitude[4],rate[3],acceleration[3];   // floats: x y z w; rad/s; g in Apple's sign, without gravity
    uint32_t more[2];
};
static_assert(sizeof(FusedMotion)==60,"the report of fusionDescriptor");
//   ambient light  0xff00, 4     ambient light events (type 12), level in lux, for CoreBrightness. The event driver has no descriptor
//                                for them: it makes a vendor event (0xff00, 4) of the 52 bytes, and light::dispatch below, in the
//                                service's dispatchEvent, turns that into the light event with the same data before anyone sees it.
static const unsigned char lightDescriptor[]={
    0x06,0x00,0xff,0x09,0x04,0xa1,0x01,0x85,0x02,0x75,0x08,0x95,0x01,0x81,0x03,0xc0,
    0x06,0x00,0xff,0x09,0x23,0xa1,0x01,0x85,0x01,             // Apple vendor, Message
    0x09,0x04,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,52,0x82,0x02,0x01,0xc0
};
extern "C" {
// per device (in the order of the kinds below): [0] started, [1] event driver found, [2] reports sent, [3] last result
volatile uint32_t wuji_motion_hid_stats[7][4];
// [0] 3 = the service's dispatch is wrapped (1 another class, 2 a slot that did not check out), [1] events turned into light events,
// [2] vendor events that did not look as expected
volatile uint32_t wuji_light_stats[3];
// the same of the cover's service: events translated, states asked for
volatile uint32_t wuji_cover_stats[3];
}
namespace table {
#if __has_feature(ptrauth_calls)
// original: where the pointer to the original function goes. It is a data pointer there, signed with discriminator 0: the cast to the
// function's type at each call signs it for that type (these sources are compiled with function pointer type discrimination).
struct Slot {unsigned index;void *function,**original;};
using Dispatch=void (*)(IOService *,OSObject *,IOOptionBits);
using CopyMatching=OSObject *(*)(IOService *,OSDictionary *);
// As edge::install (UniXNU-sheng): a checked copy of the service's vtable with some slots replaced, for this one service only. 3 done, 1
// another class, 2 a slot that did not check out (or no memory).
static uint32_t wrap(IORegistryEntry *driver,const Slot *slots,unsigned count) {
    const OSMetaClass *meta=driver->getMetaClass();
    const char *name=meta?meta->getClassName():nullptr;
    if(!name || (strcmp(name,"IOHIDEventDriver") && strcmp(name,"AppleUserHIDEventService")))return 1;
    void **table=edge::vtableOf(driver);
    void **copy=static_cast<void **>(IOMalloc(edge::kDriverSlots*sizeof(void *)));
    if(!copy)return 2;
    for(unsigned i=0;i<edge::kDriverSlots;++i) {
        void *entry=table[i],*function=entry?ptrauth_strip(entry,ptrauth_key_function_pointer):nullptr;
        if(!entry || ptrauth_sign_unauthenticated(function,ptrauth_key_function_pointer,
               ptrauth_blend_discriminator(&table[i],edge::kSlotDiversity[i]))!=entry) {
            IOFree(copy,edge::kDriverSlots*sizeof(void *));return 2;
        }
        copy[i]=function;
    }
    for(unsigned i=0;i<count;++i) {
        *slots[i].original=ptrauth_sign_unauthenticated(copy[slots[i].index],ptrauth_key_function_pointer,0);
        copy[slots[i].index]=ptrauth_strip(slots[i].function,ptrauth_key_function_pointer);
    }
    for(unsigned i=0;i<edge::kDriverSlots;++i)
        copy[i]=ptrauth_sign_unauthenticated(copy[i],ptrauth_key_function_pointer,ptrauth_blend_discriminator(&copy[i],edge::kSlotDiversity[i]));
    __asm__ volatile("dmb ish":::"memory");
    *reinterpret_cast<void **>(driver)=ptrauth_sign_unauthenticated(copy,ptrauth_key_process_independent_data,
        ptrauth_blend_discriminator(driver,edge::kVptrDiscriminator));
    return 3;
}
#endif
}  // namespace table
namespace light {
#if __has_feature(ptrauth_calls)
// The start of an event's data (IOHIDEventData.h IOHIDEVENT_BASE) and of the two kinds used here; the light event's size and layout are
// those IOHIDEventCreateAmbientLightSensorEvent gives.
struct Base {uint32_t size,type,options,depth;};
struct Vendor {Base base;uint16_t usagePage,usage;uint32_t version,length;uint8_t data[52];};
struct Light {Base base;uint32_t level,channel[4];uint8_t colorSpace,changed,pad[2];double component[3];uint32_t more[4];};
static_assert(sizeof(Vendor)==80 && sizeof(Light)==80,"a vendor event with 52 bytes is as long as a light event");
enum : uint32_t {kVendorType=1,kLightType=12};
static void *original;
static void dispatch(IOService *self,OSObject *event,IOOptionBits options) {
    if(event && event->metaCast("IOHIDEvent")) {
        uint8_t *object=reinterpret_cast<uint8_t *>(event);   // IOHIDEvent.h: _data +16, _typeMask +64
        Vendor *data=*reinterpret_cast<Vendor **>(object+16);
        uint64_t *mask=reinterpret_cast<uint64_t *>(object+64);
        if(data && data==ptrauth_strip(data,ptrauth_key_process_independent_data) && data->base.type==kVendorType &&
           data->base.size==sizeof(Vendor) && data->usagePage==0xff00 && data->usage==4 && data->length==sizeof(data->data) &&
           *mask==1ull<<kVendorType) {
            Light light;
            memset(&light,0,sizeof(light));
            light.base=data->base;
            light.base.type=kLightType;
            memcpy(reinterpret_cast<uint8_t *>(&light)+sizeof(Base),data->data,sizeof(data->data));
            memcpy(reinterpret_cast<uint8_t *>(data),&light,sizeof(light));
            *mask=1ull<<kLightType;
            wuji_light_stats[1]=wuji_light_stats[1]+1;
        } else wuji_light_stats[2]=wuji_light_stats[2]+1;
    }
    reinterpret_cast<table::Dispatch>(original)(self,event,options);
}
static void install(IORegistryEntry *driver) {
    const table::Slot slot={edge::kDispatch,reinterpret_cast<void *>(&dispatch),&original};
    if(!original)wuji_light_stats[0]=table::wrap(driver,&slot,1);
}
#else
static void install(IORegistryEntry *) {}
#endif
}  // namespace light
// Test aid, with wuji-dm-test only: logs what the fused motion's event service sends.
namespace fusion {
#if __has_feature(ptrauth_calls)
static void *original;
static void dispatch(IOService *self,OSObject *event,IOOptionBits options) {
    static unsigned seen;
    if(event && event->metaCast("IOHIDEvent") && (++seen<=3 || seen==100)) {
        uint8_t *object=reinterpret_cast<uint8_t *>(event);
        light::Vendor *data=*reinterpret_cast<light::Vendor **>(object+16);
        IOLog("wuji motion: fused event %u: type %u, %u bytes, page 0x%x usage 0x%x, %u data bytes %02x %02x %02x %02x, mask 0x%llx\n",seen,data->base.type,
              data->base.size,data->usagePage,data->usage,data->length,data->data[0],data->data[1],data->data[2],data->data[3],
              *reinterpret_cast<uint64_t *>(object+64));
    }
    reinterpret_cast<table::Dispatch>(original)(self,event,options);
}
static void install(IORegistryEntry *driver) {
    uint32_t test=0;
    const table::Slot slot={edge::kDispatch,reinterpret_cast<void *>(&dispatch),&original};
    if(!original && PE_parse_boot_argn("wuji-dm-test",&test,sizeof(test)) && test)IOLog("wuji motion: fused service %u\n",table::wrap(driver,&slot,1));
}
#else
static void install(IORegistryEntry *) {}
#endif
}  // namespace fusion
namespace cover {
#if __has_feature(ptrauth_calls)
struct Keyboard {light::Base base;uint16_t usagePage,usage;uint32_t down;};
enum : uint32_t {kKeyboardType=3};
enum : unsigned {kCopyMatching=211};   // IOHIDEventService::copyMatchingEvent, diversity 0xc58b in edge::kSlotDiversity
static void *originalDispatch,*originalCopy;
// The stand-in key becomes Apple's; true when event is one.
static bool translate(OSObject *event) {
    if(!event || !event->metaCast("IOHIDEvent"))return false;
    Keyboard *data=*reinterpret_cast<Keyboard **>(reinterpret_cast<uint8_t *>(event)+16);
    if(!data || data!=ptrauth_strip(data,ptrauth_key_process_independent_data) || data->base.type!=kKeyboardType ||
       data->base.size<sizeof(Keyboard) || data->usagePage!=kStandInPage || data->usage!=kStandInUsage)return false;
    data->usagePage=kCoverPage;data->usage=kCoverUsage;
    return true;
}
static void dispatch(IOService *self,OSObject *event,IOOptionBits options) {
    if(translate(event))wuji_cover_stats[1]=wuji_cover_stats[1]+1;
    reinterpret_cast<table::Dispatch>(originalDispatch)(self,event,options);
}
static uint32_t number(OSDictionary *matching,const char *key) {
    OSNumber *value=OSDynamicCast(OSNumber,matching->getObject(key));
    return value?value->unsigned32BitValue():0;
}
static OSObject *copyMatching(IOService *self,OSDictionary *matching) {
    if(!matching || number(matching,"EventType")!=kKeyboardType || number(matching,"UsagePage")!=kCoverPage)return reinterpret_cast<table::CopyMatching>(originalCopy)(self,matching);
    wuji_cover_stats[2]=wuji_cover_stats[2]+1;
    if(number(matching,"Usage")!=kCoverUsage)return nullptr;   // sensors 2 to 4, the attached cover: not there
    OSDictionary *asked=OSDictionary::withCapacity(3);
    OSNumber *type=OSNumber::withNumber(kKeyboardType,32),*page=OSNumber::withNumber(kStandInPage,32),*usage=OSNumber::withNumber(kStandInUsage,32);
    OSObject *event=nullptr;
    if(asked && type && page && usage && asked->setObject("EventType",type) && asked->setObject("UsagePage",page) && asked->setObject("Usage",usage))
        event=reinterpret_cast<table::CopyMatching>(originalCopy)(self,asked);
    OSSafeReleaseNULL(type);OSSafeReleaseNULL(page);OSSafeReleaseNULL(usage);OSSafeReleaseNULL(asked);
    if(event && !translate(event))OSSafeReleaseNULL(event);
    return event;
}
static void install(IORegistryEntry *driver) {
    const table::Slot slots[]={{edge::kDispatch,reinterpret_cast<void *>(&dispatch),&originalDispatch},
                               {kCopyMatching,reinterpret_cast<void *>(&copyMatching),&originalCopy}};
    if(!originalDispatch)wuji_cover_stats[0]=table::wrap(driver,slots,2);
}
#else
static void install(IORegistryEntry *) {}
#endif
}  // namespace cover
enum : unsigned {kOrientation=0,kAccel=1,kLight=2,kGyro=3,kCompass=4,kCover=5,kFusion=6};
class WujiMotionHid : public IOHIDDevice {
    OSDeclareDefaultStructors(WujiMotionHid)
    IOWorkLoop *loop=nullptr;
    IOTimerEventSource *timer=nullptr;
    unsigned kind=kOrientation;
    IORegistryEntry *driver=nullptr;   // only compared and patched while the service is attached below this device
    int32_t lastLux=-1;     // the last level sent, milli-lux
    int32_t lastCover=0;    // the last state sent; the driver starts with 0
    bool second=false;      // the set of orientation bits the next report uses
    uint32_t ticks=0;
    volatile uint32_t *stats() const {return wuji_motion_hid_stats[kind];}
    static IORegistryEntry *eventDriver(IORegistryEntry *parent,unsigned depth) {
        if(!depth)return nullptr;
        OSIterator *it=parent->getChildIterator(gIOServicePlane);if(!it)return nullptr;
        IORegistryEntry *found=nullptr;
        while(OSObject *child=it->getNextObject()) {
            IORegistryEntry *entry=OSDynamicCast(IORegistryEntry,child);
            if(entry && (found=entry->metaCast("IOHIDEventDriver")?entry:eventDriver(entry,depth-1)))break;
        }
        it->release();return found;
    }
    void report(const void *bytes,size_t size,uint64_t time=0) {
        IOBufferMemoryDescriptor *buffer=IOBufferMemoryDescriptor::withBytes(bytes,size,kIODirectionNone);
        const IOReturn result=!buffer?kIOReturnNoMemory:time?handleReportWithTime(time,buffer,kIOHIDReportTypeInput,0):
                              handleReport(buffer,kIOHIDReportTypeInput,0);
        OSSafeReleaseNULL(buffer);
        stats()[2]=stats()[2]+1;stats()[3]=(uint32_t)result;
    }
    // On the work loop.
    void sendOrientation(uint32_t orientation) {
        if(!driver || orientation<WSN_ORIENT_PORTRAIT || orientation>WSN_ORIENT_FACE_DOWN)return;
        struct __attribute__((packed)) {uint8_t id,bits[2];uint64_t time;} bytes={1,{0,0},mach_absolute_time()};
        bytes.bits[second?1:0]=(uint8_t)(1u<<orientation);
        second=!second;
        report(&bytes,sizeof(bytes));
    }
    static IOReturn orientationAction(OSObject *owner,void *orientation,void *,void *,void *) {
        static_cast<WujiMotionHid *>(owner)->sendOrientation((uint32_t)(uintptr_t)orientation);
        return kIOReturnSuccess;
    }
    // Android's frame (the reaction to gravity, mm/s^2) to Apple's (gravity itself, 1/1000 g).
    static int16_t milliG(int32_t mms2) {
        const int64_t v=-(int64_t)mms2*1000/9807;
        return (int16_t)(v<-32768?-32768:v>32767?32767:v);
    }
    static IOReturn accelAction(OSObject *owner,void *sample,void *time,void *,void *) {
        const int32_t *v=static_cast<const int32_t *>(sample);
        const struct __attribute__((packed)) {uint8_t id;int16_t axis[3];} bytes={1,{milliG(v[0]),milliG(v[1]),milliG(v[2])}};
        static_cast<WujiMotionHid *>(owner)->report(&bytes,sizeof(bytes),reinterpret_cast<uintptr_t>(time));
        return kIOReturnSuccess;
    }
    // On the work loop: the level when it moved by 3 % and 1 lux, and every 2 s anyway.
    void sendLight() {
        const int32_t lux=wuji_sensors_lux_milli;
        const int32_t moved=lux>lastLux?lux-lastLux:lastLux-lux;
        if(!wuji_sensors_stats[8] || (lastLux>=0 && (moved<1000 || moved<lastLux/33) && ticks%4))return;
        lastLux=lux;
        struct __attribute__((packed)) {uint8_t id;uint32_t level;uint8_t rest[48];} bytes={1,(uint32_t)((lux+500)/1000),{0}};
        static_assert(sizeof(bytes)==53,"the report of lightDescriptor");
        report(&bytes,sizeof(bytes));
    }
    static IOReturn axesAction(OSObject *owner,void *sample,void *time,void *,void *) {
        const int32_t *v=static_cast<const int32_t *>(sample);
        const struct __attribute__((packed)) {uint8_t id;int32_t axis[3];} bytes={1,{v[0],v[1],v[2]}};
        static_cast<WujiMotionHid *>(owner)->report(&bytes,sizeof(bytes),reinterpret_cast<uintptr_t>(time));
        return kIOReturnSuccess;
    }
    // wuji-dm-test=<reports>: test only (off unless set), that many reports carry a known pattern first.
    static IOReturn fusionAction(OSObject *owner,void *sample,void *time,void *,void *) {
        static uint32_t test=~0u;
        if(test==~0u){test=0;PE_parse_boot_argn("wuji-dm-test",&test,sizeof(test));}
        static const int32_t pattern[WUJI_FUSION_VALUES]={107374182,214748365,322122547,995747900,1<<20,2<<20,3<<20,4<<20,5<<20,6<<20};
        WujiMotionHid *self=static_cast<WujiMotionHid *>(owner);
        const bool known=self->stats()[2]<test;
        const int32_t *v=known?pattern:static_cast<const int32_t *>(sample);
        struct __attribute__((packed)) {uint8_t id;FusedMotion motion;} bytes;
        memset(&bytes,0,sizeof(bytes));
        bytes.id=1;bytes.motion.type=3;bytes.motion.status=0x100;bytes.motion.time=reinterpret_cast<uintptr_t>(time);
        for(unsigned i=0;i<4;++i)bytes.motion.attitude[i]=wsn_f32_bits(v[WUJI_FUSION_ATTITUDE+i],30);
        for(unsigned i=0;i<3;++i) {
            bytes.motion.rate[i]=wsn_f32_bits(v[WUJI_FUSION_RATE+i],20);
            bytes.motion.acceleration[i]=wsn_f32_bits(known?v[WUJI_FUSION_ACCELERATION+i]:-v[WUJI_FUSION_ACCELERATION+i],20);
        }
        self->report(&bytes,sizeof(bytes),reinterpret_cast<uintptr_t>(time));
        return kIOReturnSuccess;
    }
    // On the work loop. wuji-hall-test=<uptime s>: test only (off unless set), the cover "closes" then for 8 s.
    void sendCover() {
        static uint32_t test=~0u;
        if(test==~0u){test=0;PE_parse_boot_argn("wuji-hall-test",&test,sizeof(test));}
        int32_t now=wuji_sensors_cover>0;
        if(test) {
            uint64_t ns;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
            now=ns/1000000000ull>=test && ns/1000000000ull<test+8;
        }
        if(now==lastCover)return;
        lastCover=now;
        const uint8_t bytes[2]={1,(uint8_t)now};
        report(bytes,sizeof(bytes));
        IOLog("wuji motion: the cover %s, result 0x%x; service %u, %u events, %u questions\n",now?"closes":"opens",stats()[3],
              wuji_cover_stats[0],wuji_cover_stats[1],wuji_cover_stats[2]);
    }
    unsigned sensor() const {return kind==kAccel?WUJI_SENSOR_ACCEL:kind==kGyro?WUJI_SENSOR_GYRO:
                                     kind==kCompass?WUJI_SENSOR_MAG:WUJI_SENSOR_FUSION;}
    bool motion() const {return kind==kAccel || kind==kGyro || kind==kCompass || kind==kFusion;}
    // From the sensor's DSP thread.
    static void orientationChanged(void *context,uint32_t orientation,const int32_t *) {
        WujiMotionHid *self=static_cast<WujiMotionHid *>(context);
        self->loop->runAction(&WujiMotionHid::orientationAction,self,reinterpret_cast<void *>((uintptr_t)orientation));
    }
    static void sampled(void *context,const int32_t *sample,uint64_t time) {
        WujiMotionHid *self=static_cast<WujiMotionHid *>(context);
        if(self->driver)self->loop->runAction(self->kind==kAccel?&WujiMotionHid::accelAction:self->kind==kFusion?&WujiMotionHid::fusionAction:
                                              &WujiMotionHid::axesAction,self,const_cast<int32_t *>(sample),
                                              reinterpret_cast<void *>(static_cast<uintptr_t>(time)));
    }
    // Waits for the event driver. The current orientation is sent again every 5 s: a CoreMotion client that starts (at boot, after the
    // lock screen) asks the sensor processor for the last one over a private plug-in we do not have, and knows none until an event.
    static void tick(OSObject *owner,IOTimerEventSource *source) {
        WujiMotionHid *self=static_cast<WujiMotionHid *>(owner);
        if(!self->driver && (self->driver=eventDriver(self,4))) {
            if(self->kind==kLight)light::install(self->driver);
            if(self->kind==kCover)cover::install(self->driver);
            if(self->kind==kFusion)fusion::install(self->driver);
        }
        self->stats()[1]=self->driver!=nullptr;
        // backboardd asks the cover's service once, about a second after the driver has attached
        if(!self->driver){source->setTimeoutMS(self->kind==kCover?20:1000);return;}
        if(self->kind==kCover){self->sendCover();source->setTimeoutMS(250);return;}
        if(self->kind==kGyro || self->kind==kCompass || self->kind==kFusion)return;
        const uint32_t now=wuji_sensors_orientation;
        if(now) {
            if(self->kind==kOrientation)self->sendOrientation(now);
            if(self->kind==kLight)self->sendLight();
            if(++self->ticks<=2 || self->ticks==24)
                IOLog("wuji motion: %s: %u reports, result 0x%x, orientation %u, accel %d %d %d mm/s^2, %d milli-lux, light %u %u %u\n",
                      names[self->kind],self->stats()[2],self->stats()[3],now,wuji_sensors_accel[0],wuji_sensors_accel[1],
                      wuji_sensors_accel[2],wuji_sensors_lux_milli,wuji_light_stats[0],wuji_light_stats[1],wuji_light_stats[2]);
        }
        if(self->kind!=kAccel || self->ticks<24)source->setTimeoutMS(self->kind==kLight?500:5000);
    }
public:
    static constexpr const char *const names[7]={"wuji orientation","wuji accelerometer","wuji ambient light","wuji gyroscope","wuji compass",
                                                  "wuji cover","wuji fused motion"};
    void setKind(unsigned which) {kind=which;}
    IOWorkLoop *getWorkLoop() const override {return loop;}
    OSString *newTransportString() const override {return OSString::withCString("SPU");}
    OSString *newProductString() const override {return OSString::withCString(names[kind]);}
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if(!out)return kIOReturnBadArgument;
        const void *bytes=orientationDescriptor;size_t size=sizeof(orientationDescriptor);
        if(kind==kAccel){bytes=accelDescriptor;size=sizeof(accelDescriptor);}
        if(kind==kLight){bytes=lightDescriptor;size=sizeof(lightDescriptor);}
        if(kind==kGyro){bytes=gyroDescriptor;size=sizeof(gyroDescriptor);}
        if(kind==kCompass){bytes=compassDescriptor;size=sizeof(compassDescriptor);}
        if(kind==kCover){bytes=coverDescriptor;size=sizeof(coverDescriptor);}
        if(kind==kFusion){bytes=fusionDescriptor;size=sizeof(fusionDescriptor);}
        *out=IOBufferMemoryDescriptor::withBytes(bytes,size,kIODirectionNone);
        return *out?kIOReturnSuccess:kIOReturnNoMemory;
    }
    // The report interval (INTERVAL_FEATURE), with or without its report number in front.
    IOReturn setReport(IOMemoryDescriptor *report,IOHIDReportType type,IOOptionBits options) override {
        uint8_t bytes[5]={0};
        const IOByteCount length=report?report->getLength():0;
        if(!motion() || type!=kIOHIDReportTypeFeature || (length!=4 && length!=5))return kIOReturnUnsupported;
        if(report->readBytes(0,bytes,length)!=length)return kIOReturnIOError;
        uint32_t interval;memcpy(&interval,bytes+length-4,4);
        static unsigned logged;
        if(logged++<40)IOLog("wuji motion: %s: a client asks for an interval of %u us (report 0x%x, %u reports so far)\n",names[kind],interval,
                             (unsigned)options&0xff,stats()[2]);
        wuji_sensors_set_interval(sensor(),interval);
        return kIOReturnSuccess;
    }
    bool start(IOService *provider) override {
        loop=IOWorkLoop::workLoop();if(!loop)return false;
        setProperty("HIDDefaultBehavior",true);
        setProperty("Built-In",true);
        if(!IOHIDDevice::start(provider))return false;
        timer=IOTimerEventSource::timerEventSource(this,tick);
        if(!timer || loop->addEventSource(timer)!=kIOReturnSuccess){OSSafeReleaseNULL(timer);IOHIDDevice::stop(provider);return false;}
        stats()[0]=1;
        if(motion())wuji_sensors_set_sample_sink(sensor(),&WujiMotionHid::sampled,this);
        else if(kind==kOrientation)wuji_sensors_set_sink(&WujiMotionHid::orientationChanged,this);
        timer->setTimeoutMS(1000);
        return true;
    }
    void stop(IOService *provider) override {
        if(motion())wuji_sensors_set_sample_sink(sensor(),nullptr,nullptr);
        else if(kind==kOrientation)wuji_sensors_set_sink(nullptr,nullptr);
        if(timer){timer->cancelTimeout();loop->removeEventSource(timer);OSSafeReleaseNULL(timer);}
        IOHIDDevice::stop(provider);
    }
    void free() override {OSSafeReleaseNULL(loop);IOHIDDevice::free();}
};
OSDefineMetaClassAndStructors(WujiMotionHid,IOHIDDevice)
extern "C" IOService *wuji_motion_hid_allocate(unsigned kind) {
    WujiMotionHid *device=new WujiMotionHid;
    if(device)device->setKind(kind);
    return device;
}
