#include "VirtualHidBridge.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOReturn.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <dlfcn.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

typedef CFTypeRef (*IOHIDUserDeviceCreateWithPropertiesFn)(CFAllocatorRef, CFDictionaryRef, IOOptionBits);
typedef IOReturn (*IOHIDUserDeviceHandleReportFn)(CFTypeRef, const uint8_t *, CFIndex);

// Boot Keyboard (Report ID 1) + Consumer Control (Report ID 2) + Consumer Globe/Fn (Report ID 3, 0x0C:0x029D)
static const uint8_t kHidDescriptor[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x85, 0x01,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0xE7,
    0x05, 0x07, 0x19, 0x00, 0x29, 0xE7, 0x81, 0x00,
    0xC0,
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
    0x85, 0x02,
    0x15, 0x00, 0x26, 0xFF, 0x03,
    0x19, 0x00, 0x2A, 0xFF, 0x03,
    0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
    0xC0,
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
    0x85, 0x03,
    0x0A, 0x9D, 0x02,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
    0x75, 0x07, 0x95, 0x01, 0x81, 0x01,
    0xC0
};

static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static CFTypeRef gDev = NULL;
static IOHIDUserDeviceHandleReportFn gHandleReport = NULL;
static int gInitAttempted = 0;
static uint8_t gHeldMods = 0;
static uint8_t gHeldFn = 0;

static void init_locked(void) {
    if (gDev || gInitAttempted) return;
    gInitAttempted = 1;
    IOHIDUserDeviceCreateWithPropertiesFn createFn =
        (IOHIDUserDeviceCreateWithPropertiesFn)dlsym(RTLD_DEFAULT, "IOHIDUserDeviceCreateWithProperties");
    gHandleReport = (IOHIDUserDeviceHandleReportFn)dlsym(RTLD_DEFAULT, "IOHIDUserDeviceHandleReport");
    if (!createFn || !gHandleReport) return;
    CFDataRef desc = CFDataCreate(kCFAllocatorDefault, kHidDescriptor, sizeof(kHidDescriptor));
    if (!desc) return;
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!props) { CFRelease(desc); return; }
    int32_t vid = 0x1af4, pid = 0x4b42;
    CFNumberRef nVid = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &vid);
    CFNumberRef nPid = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pid);
    CFDictionarySetValue(props, CFSTR(kIOHIDReportDescriptorKey), desc);
    CFDictionarySetValue(props, CFSTR(kIOHIDVendorIDKey), nVid);
    CFDictionarySetValue(props, CFSTR(kIOHIDProductIDKey), nPid);
    CFDictionarySetValue(props, CFSTR(kIOHIDProductKey), CFSTR("Elden Virtual Keyboard"));
    CFDictionarySetValue(props, CFSTR(kIOHIDManufacturerKey), CFSTR("Piano"));
    CFDictionarySetValue(props, CFSTR(kIOHIDTransportKey), CFSTR("Virtual"));
    gDev = createFn(kCFAllocatorDefault, props, 0);
    CFRelease(nVid);
    CFRelease(nPid);
    CFRelease(props);
    CFRelease(desc);
}

int piano_vhid_init(void) {
    pthread_mutex_lock(&gLock);
    init_locked();
    int ok = gDev != NULL;
    pthread_mutex_unlock(&gLock);
    return ok;
}

int piano_vhid_connected(void) { return piano_vhid_init(); }

int piano_vhid_key_tap(uint8_t mods, uint8_t usage) {
    pthread_mutex_lock(&gLock);
    init_locked();
    if (!gDev || !gHandleReport) { pthread_mutex_unlock(&gLock); return 0; }
    uint8_t down[9] = { 0x01, (uint8_t)(mods | gHeldMods), 0x00, usage, 0, 0, 0, 0, 0 };
    uint8_t up[9]   = { 0x01, gHeldMods, 0x00, 0x00, 0, 0, 0, 0, 0 };
    IOReturn r1 = gHandleReport(gDev, down, sizeof(down));
    usleep(8000);
    IOReturn r2 = gHandleReport(gDev, up, sizeof(up));
    pthread_mutex_unlock(&gLock);
    return (r1 == kIOReturnSuccess && r2 == kIOReturnSuccess) ? 1 : 0;
}

int piano_vhid_set_modifiers(uint8_t mods) {
    pthread_mutex_lock(&gLock);
    init_locked();
    if (!gDev || !gHandleReport) { pthread_mutex_unlock(&gLock); return 0; }
    gHeldMods = mods;
    uint8_t report[9] = { 0x01, gHeldMods, 0x00, 0, 0, 0, 0, 0, 0 };
    IOReturn r = gHandleReport(gDev, report, sizeof(report));
    pthread_mutex_unlock(&gLock);
    return (r == kIOReturnSuccess) ? 1 : 0;
}

int piano_vhid_set_fn(uint8_t down) {
    pthread_mutex_lock(&gLock);
    init_locked();
    if (!gDev || !gHandleReport) { pthread_mutex_unlock(&gLock); return 0; }
    gHeldFn = down ? 1 : 0;
    uint8_t report[2] = { 0x03, gHeldFn };
    IOReturn r = gHandleReport(gDev, report, sizeof(report));
    pthread_mutex_unlock(&gLock);
    return (r == kIOReturnSuccess) ? 1 : 0;
}

int piano_vhid_consumer_tap(uint16_t usage) {
    pthread_mutex_lock(&gLock);
    init_locked();
    if (!gDev || !gHandleReport) { pthread_mutex_unlock(&gLock); return 0; }
    uint8_t down[3] = { 0x02, (uint8_t)(usage & 0xff), (uint8_t)((usage >> 8) & 0xff) };
    uint8_t up[3]   = { 0x02, 0x00, 0x00 };
    IOReturn r1 = gHandleReport(gDev, down, sizeof(down));
    usleep(12000);
    IOReturn r2 = gHandleReport(gDev, up, sizeof(up));
    pthread_mutex_unlock(&gLock);
    return (r1 == kIOReturnSuccess && r2 == kIOReturnSuccess) ? 1 : 0;
}

int piano_vhid_clear_all(void) {
    pthread_mutex_lock(&gLock);
    init_locked();
    if (!gDev || !gHandleReport) { pthread_mutex_unlock(&gLock); return 0; }
    gHeldMods = 0;
    gHeldFn = 0;
    uint8_t up1[9] = { 0x01, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t up3[2] = { 0x03, 0 };
    IOReturn r1 = gHandleReport(gDev, up1, sizeof(up1));
    IOReturn r3 = gHandleReport(gDev, up3, sizeof(up3));
    pthread_mutex_unlock(&gLock);
    return (r1 == kIOReturnSuccess && r3 == kIOReturnSuccess) ? 1 : 0;
}
