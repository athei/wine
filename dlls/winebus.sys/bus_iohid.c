/*  Bus like function for mac HID devices
 *
 * Copyright 2016 CodeWeavers, Aric Stewart
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdarg.h>
#include <sys/types.h>

#ifdef __APPLE__
#define DWORD UInt32
#define LPDWORD UInt32*
#define LONG SInt32
#define LPLONG SInt32*
#define E_PENDING __carbon_E_PENDING
#define ULONG __carbon_ULONG
#define E_INVALIDARG __carbon_E_INVALIDARG
#define E_OUTOFMEMORY __carbon_E_OUTOFMEMORY
#define E_HANDLE __carbon_E_HANDLE
#define E_ACCESSDENIED __carbon_E_ACCESSDENIED
#define E_UNEXPECTED __carbon_E_UNEXPECTED
#define E_FAIL __carbon_E_FAIL
#define E_ABORT __carbon_E_ABORT
#define E_POINTER __carbon_E_POINTER
#define E_NOINTERFACE __carbon_E_NOINTERFACE
#define E_NOTIMPL __carbon_E_NOTIMPL
#define S_FALSE __carbon_S_FALSE
#define S_OK __carbon_S_OK
#define HRESULT_FACILITY __carbon_HRESULT_FACILITY
#define IS_ERROR __carbon_IS_ERROR
#define FAILED __carbon_FAILED
#define SUCCEEDED __carbon_SUCCEEDED
#define MAKE_HRESULT __carbon_MAKE_HRESULT
#define HRESULT __carbon_HRESULT
#define STDMETHODCALLTYPE __carbon_STDMETHODCALLTYPE
#define PAGE_SHIFT __carbon_PAGE_SHIFT
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/usb/IOUSBLib.h>
#undef ULONG
#undef E_INVALIDARG
#undef E_OUTOFMEMORY
#undef E_HANDLE
#undef E_ACCESSDENIED
#undef E_UNEXPECTED
#undef E_FAIL
#undef E_ABORT
#undef E_POINTER
#undef E_NOINTERFACE
#undef E_NOTIMPL
#undef S_FALSE
#undef S_OK
#undef HRESULT_FACILITY
#undef IS_ERROR
#undef FAILED
#undef SUCCEEDED
#undef MAKE_HRESULT
#undef HRESULT
#undef STDMETHODCALLTYPE
#undef DWORD
#undef LPDWORD
#undef LONG
#undef LPLONG
#undef E_PENDING
#undef PAGE_SHIFT
#endif /* __APPLE__ */

#include <pthread.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winioctl.h"
#include "ddk/wdm.h"
#include "ddk/hidtypes.h"
#include "wine/debug.h"

#include "unix_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(hid);
#ifdef __APPLE__

const char *debugstr_cf(CFTypeRef t)
{
    CFStringRef s;
    const char* ret;

    if (!t) return "(null)";

    if (CFGetTypeID(t) == CFStringGetTypeID())
        s = CFStringCreateWithFormat(NULL, NULL, CFSTR("\"%@\""), t);
    else
        s = CFCopyDescription(t);
    ret = CFStringGetCStringPtr(s, kCFStringEncodingUTF8);
    if (ret) ret = __wine_dbg_strdup(ret);
    if (!ret)
    {
        char buf[300];
        CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8);
        ret = __wine_dbg_strdup(buf);
    }
    CFRelease(s);
    return ret;
}

static pthread_mutex_t iohid_cs = PTHREAD_MUTEX_INITIALIZER;

static IOHIDManagerRef hid_manager;
static CFRunLoopRef run_loop;
static pthread_t bus_thread;
static struct list event_queue = LIST_INIT(event_queue);
static struct list device_list = LIST_INIT(device_list);
static const struct bus_options *options;

static pthread_mutex_t request_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t request_cond = PTHREAD_COND_INITIALIZER;
static struct list request_list = LIST_INIT(request_list);
static CFRunLoopSourceRef request_source;

struct iohid_device
{
    struct unix_device unix_device;
    IOHIDDeviceRef device;
    uint8_t *buffer;
};

struct report_callback_request
{
    struct list entry;
    struct iohid_device *impl;
    CFIndex length;
    BOOL enable;
    BOOL done;
};

static inline struct iohid_device *impl_from_unix_device(struct unix_device *iface)
{
    return CONTAINING_RECORD(iface, struct iohid_device, unix_device);
}

static struct iohid_device *find_device_from_iohid(IOHIDDeviceRef IOHIDDevice)
{
    struct iohid_device *impl;

    LIST_FOR_EACH_ENTRY(impl, &device_list, struct iohid_device, unix_device.entry)
        if (impl->device == IOHIDDevice) return impl;

    return NULL;
}

static void CFStringToWSTR(CFStringRef cstr, LPWSTR wstr, int length)
{
    int len = min(CFStringGetLength(cstr), length - 1);
    CFStringGetCharacters(cstr, CFRangeMake(0, len), (UniChar*)wstr);
    wstr[len] = 0;
}

static DWORD CFNumberToDWORD(CFNumberRef num)
{
    int dwNum = 0;
    if (num)
        CFNumberGetValue(num, kCFNumberIntType, &dwNum);
    return dwNum;
}

static void handle_IOHIDDeviceIOHIDReportCallback(void *context,
        IOReturn result, void *sender, IOHIDReportType type,
        uint32_t reportID, uint8_t *report, CFIndex report_length)
{
    struct unix_device *iface = (struct unix_device *)context;
    bus_event_queue_input_report(&event_queue, iface, report, report_length);
}

static void iohid_device_destroy(struct unix_device *iface)
{
    struct iohid_device *impl = impl_from_unix_device(iface);

    CFRelease(impl->device);
    free(impl->buffer);
}

/* called with iohid_cs held, on the bus thread or after its run loop exited */
static void change_report_callback(struct report_callback_request *request)
{
    struct iohid_device *impl = request->impl;

    if (request->enable)
    {
        IOHIDDeviceRegisterInputReportCallback(impl->device, impl->buffer, request->length,
                                               handle_IOHIDDeviceIOHIDReportCallback, &impl->unix_device);
        return;
    }

    IOHIDDeviceRegisterInputReportCallback(impl->device, NULL, 0, NULL, NULL);
    list_remove(&impl->unix_device.entry);
}

static void process_report_callback_requests(void *info)
{
    struct report_callback_request *request, *next;

    pthread_mutex_lock(&request_mutex);
    LIST_FOR_EACH_ENTRY_SAFE(request, next, &request_list, struct report_callback_request, entry)
    {
        list_remove(&request->entry);
        change_report_callback(request);
        request->done = TRUE;
    }
    pthread_cond_broadcast(&request_cond);
    pthread_mutex_unlock(&request_mutex);
}

/* The run loop writes reports into the buffer and calls the callback on the bus thread,
 * which holds iohid_cs while it runs, for up to its 10 s timeout. Change the callback
 * between two of its callbacks there instead of waiting for the lock. */
static void run_report_callback_request(struct report_callback_request *request)
{
    pthread_mutex_lock(&request_mutex);
    if (request_source && !pthread_equal(pthread_self(), bus_thread))
    {
        list_add_tail(&request_list, &request->entry);
        CFRunLoopSourceSignal(request_source);
        CFRunLoopWakeUp(run_loop);
        while (!request->done) pthread_cond_wait(&request_cond, &request_mutex);
        pthread_mutex_unlock(&request_mutex);
        return;
    }
    pthread_mutex_unlock(&request_mutex);

    pthread_mutex_lock(&iohid_cs);
    change_report_callback(request);
    pthread_mutex_unlock(&iohid_cs);
}

static NTSTATUS iohid_device_start(struct unix_device *iface)
{
    struct report_callback_request request = {.impl = impl_from_unix_device(iface), .enable = TRUE};
    struct iohid_device *impl = request.impl;
    CFNumberRef num;

    num = IOHIDDeviceGetProperty(impl->device, CFSTR(kIOHIDMaxInputReportSizeKey));
    request.length = CFNumberToDWORD(num);
    impl->buffer = malloc(request.length);

    run_report_callback_request(&request);
    return STATUS_SUCCESS;
}

static void iohid_device_stop(struct unix_device *iface)
{
    struct report_callback_request request = {.impl = impl_from_unix_device(iface), .enable = FALSE};

    run_report_callback_request(&request);
}

static NTSTATUS iohid_device_get_report_descriptor(struct unix_device *iface, BYTE *buffer,
                                                   UINT length, UINT *out_length)
{
    struct iohid_device *impl = impl_from_unix_device(iface);
    CFDataRef data = IOHIDDeviceGetProperty(impl->device, CFSTR(kIOHIDReportDescriptorKey));
    int data_length;
    const UInt8 *ptr;

    if (!data || CFGetTypeID(data) != CFDataGetTypeID())
    {
        WARN("Device %p has no report descriptor.\n", impl->device);
        return STATUS_UNSUCCESSFUL;
    }

    data_length = CFDataGetLength(data);
    *out_length = data_length;
    if (length < data_length)
        return STATUS_BUFFER_TOO_SMALL;

    ptr = CFDataGetBytePtr(data);
    memcpy(buffer, ptr, data_length);
    return STATUS_SUCCESS;
}

static void iohid_device_set_output_report(struct unix_device *iface, HID_XFER_PACKET *packet, IO_STATUS_BLOCK *io)
{
    IOReturn result;
    struct iohid_device *impl = impl_from_unix_device(iface);
    result = IOHIDDeviceSetReport(impl->device, kIOHIDReportTypeOutput, packet->reportId,
                                  packet->reportBuffer, packet->reportBufferLen);
    if (result == kIOReturnSuccess)
    {
        io->Information = packet->reportBufferLen;
        io->Status = STATUS_SUCCESS;
    }
    else
    {
        io->Information = 0;
        io->Status = STATUS_UNSUCCESSFUL;
    }
}

static void iohid_device_get_feature_report(struct unix_device *iface, HID_XFER_PACKET *packet, IO_STATUS_BLOCK *io)
{
    IOReturn ret;
    CFIndex report_length = packet->reportBufferLen;
    struct iohid_device *impl = impl_from_unix_device(iface);

    ret = IOHIDDeviceGetReport(impl->device, kIOHIDReportTypeFeature, packet->reportId,
                               packet->reportBuffer, &report_length);
    if (ret == kIOReturnSuccess)
    {
        io->Information = report_length;
        io->Status = STATUS_SUCCESS;
    }
    else
    {
        io->Information = 0;
        io->Status = STATUS_UNSUCCESSFUL;
    }
}

static void iohid_device_set_feature_report(struct unix_device *iface, HID_XFER_PACKET *packet, IO_STATUS_BLOCK *io)
{
    IOReturn result;
    struct iohid_device *impl = impl_from_unix_device(iface);

    result = IOHIDDeviceSetReport(impl->device, kIOHIDReportTypeFeature, packet->reportId,
                                  packet->reportBuffer, packet->reportBufferLen);
    if (result == kIOReturnSuccess)
    {
        io->Information = packet->reportBufferLen;
        io->Status = STATUS_SUCCESS;
    }
    else
    {
        io->Information = 0;
        io->Status = STATUS_UNSUCCESSFUL;
    }
}

static const struct raw_device_vtbl iohid_device_vtbl =
{
    iohid_device_destroy,
    iohid_device_start,
    iohid_device_stop,
    iohid_device_get_report_descriptor,
    iohid_device_set_output_report,
    iohid_device_get_feature_report,
    iohid_device_set_feature_report,
};

static io_service_t get_parent_class_object(io_service_t dev, const io_name_t class_name)
{
    io_service_t tmp = dev, tmp2 = 0;

    while (!IORegistryEntryGetParentEntry(tmp, kIOServicePlane, &tmp2))
    {
        if (tmp != dev) IOObjectRelease(tmp);
        tmp = tmp2;
        if (IOObjectConformsTo(tmp, class_name)) return tmp;
    }
    if (tmp && tmp != dev) IOObjectRelease(tmp);
    return 0;
}

static BOOL get_ioregistry_number_value(io_service_t dev, CFStringRef property, UINT *val)
{
    CFDataRef data;
    BOOL ret;

    *val = 0;
    if (!(data = IORegistryEntryCreateCFProperty(dev, property, kCFAllocatorDefault, 0)))
    {
        WARN("Failed to get property %s.\n", debugstr_cf(property));
        return FALSE;
    }

    if ((ret = (CFGetTypeID(data) == CFNumberGetTypeID())))
        *val = CFNumberToDWORD((CFNumberRef)data);
    if (!ret) ERR("Got wrong data type %lu for property %s.\n", CFGetTypeID(data), debugstr_cf(property));
    CFRelease(data);
    return ret;
}

static UINT get_usb_device_number_of_interfaces(io_service_t usb_host_iface)
{
    io_service_t parent, child = 0;
    io_iterator_t iterator = 0;
    UINT iface_count = 0;

    if (IORegistryEntryGetParentEntry(usb_host_iface, kIOServicePlane, &parent))
    {
        ERR("Failed to get parent.\n");
        return -1;
    }

    if (IORegistryEntryGetChildIterator(parent, kIOServicePlane, &iterator))
    {
        ERR("Failed to get child iterator.\n");
        IOObjectRelease(parent);
        return -1;
    }

    while ((child = IOIteratorNext(iterator)))
    {
        if (IOObjectConformsTo(child, kIOUSBHostInterfaceClassName)
                || IOObjectConformsTo(child, kIOUSBInterfaceClassName))
            iface_count++;
        IOObjectRelease(child);
    }

    IOObjectRelease(parent);
    IOObjectRelease(iterator);
    return (iface_count != 0) ? iface_count : -1;
}

static void get_usb_device_info(io_service_t usb_hid_dev, struct device_desc *desc)
{
    UINT class = 0, subclass = 0, protocol = 0, num_ifaces = 0, iface_num = -1;
    io_service_t usb_host_iface = 0;
    BOOL ret = FALSE;

    if (!(usb_host_iface = get_parent_class_object(usb_hid_dev, kIOUSBHostInterfaceClassName))
            && !(usb_host_iface = get_parent_class_object(usb_hid_dev, kIOUSBInterfaceClassName)))
    {
        ERR("Failed to get IOUSBHostInterface class object.\n");
        goto exit;
    }

    if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceClass), &class))) goto exit;
    if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceSubClass), &subclass))) goto exit;
    if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceProtocol), &protocol))) goto exit;
    if ((num_ifaces = get_usb_device_number_of_interfaces(usb_host_iface)) == 1) iface_num = -1;
    else if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceNumber), &iface_num))) goto exit;

    desc->bus_id = ((class & 0xff) << 16) | ((subclass & 0xff) << 8) | (protocol & 0xff);
    desc->interface = iface_num;
exit:
    if (usb_host_iface) IOObjectRelease(usb_host_iface);
    if (!ret) desc->bus_type = BUS_TYPE_UNKNOWN;
}

static BOOL is_joystick_or_gamepad(const USAGE_AND_PAGE *usages)
{
    return usages->UsagePage == HID_USAGE_PAGE_GENERIC &&
           (usages->Usage == HID_USAGE_GENERIC_JOYSTICK || usages->Usage == HID_USAGE_GENERIC_GAMEPAD);
}

static void handle_DeviceMatchingCallback(void *context, IOReturn result, void *sender, IOHIDDeviceRef IOHIDDevice)
{
    struct device_desc desc =
    {
        .interface = -1, .bus_id = -1, .is_hidraw = TRUE,
        .parent = { '/','b','u','s','/','i','o','h','i','d',0 },
    };
    struct iohid_device *impl;
    USAGE_AND_PAGE usages;
    CFStringRef str;

    usages.UsagePage = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDPrimaryUsagePageKey)));
    usages.Usage = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDPrimaryUsageKey)));

    desc.vid = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDVendorIDKey)));
    desc.pid = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDProductIDKey)));
    desc.version = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDVersionNumberKey)));
    desc.index = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDLocationIDKey)));

    if ((str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDTransportKey))))
    {
        if (!CFStringCompare(str, CFSTR(kIOHIDTransportBluetoothValue), 0) ||
                            !CFStringCompare(str, CFSTR(kIOHIDTransportBluetoothLowEnergyValue), 0))
            desc.bus_type = BUS_TYPE_BLUETOOTH;
        else if (!CFStringCompare(str, CFSTR(kIOHIDTransportUSBValue), 0))
            desc.bus_type = BUS_TYPE_USB;
    }

    if (!is_joystick_or_gamepad(&usages))
    {
        /* winebus isn't currently meant to handle anything but these, and
         * opening keyboards, mice, or the Touch Bar on older MacBooks triggers
         * a permissions dialog for input monitoring.
         */
        WARN("Ignoring HID device %p (vid %04x, pid %04x): not a joystick or gamepad\n", IOHIDDevice, desc.vid, desc.pid);
        return;
    }

    if (desc.bus_type == BUS_TYPE_USB) get_usb_device_info(IOHIDDeviceGetService(IOHIDDevice), &desc);

    if (IOHIDDeviceOpen(IOHIDDevice, 0) != kIOReturnSuccess)
    {
        ERR("Failed to open HID device %p (vid %04x, pid %04x)\n", IOHIDDevice, desc.vid, desc.pid);
        return;
    }
    IOHIDDeviceScheduleWithRunLoop(IOHIDDevice, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);

    str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDManufacturerKey));
    if (str) CFStringToWSTR(str, desc.manufacturer, ARRAY_SIZE(desc.manufacturer));
    str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDProductKey));
    if (str) CFStringToWSTR(str, desc.product, ARRAY_SIZE(desc.product));
    str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDSerialNumberKey));
    if (str) CFStringToWSTR(str, desc.serialnumber, ARRAY_SIZE(desc.serialnumber));

    if (IOHIDDeviceConformsTo(IOHIDDevice, kHIDPage_GenericDesktop, kHIDUsage_GD_GamePad) ||
       IOHIDDeviceConformsTo(IOHIDDevice, kHIDPage_GenericDesktop, kHIDUsage_GD_Joystick))
    {
        if (is_xbox_gamepad(desc.vid, desc.pid))
            desc.is_gamepad = TRUE;
    }

    TRACE("dev %p, desc %s.\n", IOHIDDevice, debugstr_device_desc(&desc));

    if (!(impl = raw_device_create(&iohid_device_vtbl, sizeof(struct iohid_device)))) return;
    list_add_tail(&device_list, &impl->unix_device.entry);
    impl->device = (IOHIDDeviceRef)CFRetain(IOHIDDevice);
    impl->buffer = NULL;

    if (!bus_event_queue_device_created(&event_queue, &impl->unix_device, &desc))
    {
        /* the reference raw_device_create gave us is the only one */
        list_remove(&impl->unix_device.entry);
        iohid_device_destroy(&impl->unix_device);
        free(impl);
    }
}

static void handle_RemovalCallback(void *context, IOReturn result, void *sender, IOHIDDeviceRef IOHIDDevice)
{
    struct iohid_device *impl;

    TRACE("OS/X IOHID Device Removed %p\n", IOHIDDevice);
    IOHIDDeviceRegisterInputReportCallback(IOHIDDevice, NULL, 0, NULL, NULL);
    IOHIDDeviceUnscheduleFromRunLoop(IOHIDDevice, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDDeviceClose(IOHIDDevice, 0);

    impl = find_device_from_iohid(IOHIDDevice);
    if (impl) bus_event_queue_device_removed(&event_queue, &impl->unix_device);
    else WARN("failed to find device for iohid device %p\n", IOHIDDevice);
}

static BOOL report_descriptor_has_pid(const UInt8 *desc, CFIndex length)
{
    CFIndex pos = 0;

    while (pos < length)
    {
        UInt8 prefix = desc[pos], size = prefix & 3, type = (prefix >> 2) & 3, tag = prefix >> 4;
        UInt32 value = 0;
        UInt8 i;

        if (prefix == 0xfe) /* long item: size, tag, then size bytes of data */
        {
            if (length - pos < 3) return FALSE;
            pos += 3 + desc[pos + 1];
            continue;
        }

        if (size == 3) size = 4;
        if (length - pos - 1 < size) return FALSE;
        for (i = 0; i < size; i++) value |= (UInt32)desc[pos + 1 + i] << (8 * i);
        pos += 1 + size;

        /* a global Usage Page item, or a local Usage item with its usage page in the high word */
        if (type == 1 && tag == 0 && value == HID_USAGE_PAGE_PID) return TRUE;
        if (type == 2 && tag == 0 && size == 4 && (value >> 16) == HID_USAGE_PAGE_PID) return TRUE;
    }

    return FALSE;
}

static BOOL set_matching_number(CFMutableDictionaryRef matching, CFStringRef key, SInt32 value)
{
    CFNumberRef number;

    if (!(number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value))) return FALSE;
    CFDictionarySetValue(matching, key, number);
    CFRelease(number);
    return TRUE;
}

NTSTATUS iohid_device_has_pid(void *args)
{
    struct iohid_device_has_pid_params *params = args;
    CFMutableDictionaryRef matching;
    io_iterator_t iterator;
    io_service_t service;
    CFTypeRef data;

    params->has_pid = FALSE;

    if (!(matching = IOServiceMatching(kIOHIDDeviceKey))) return STATUS_NO_MEMORY;
    if (!set_matching_number(matching, CFSTR(kIOHIDVendorIDKey), params->vid) ||
        !set_matching_number(matching, CFSTR(kIOHIDProductIDKey), params->pid))
    {
        CFRelease(matching);
        return STATUS_NO_MEMORY;
    }

    /* IOServiceGetMatchingServices releases the matching dictionary */
    if (IOServiceGetMatchingServices(0, matching, &iterator) != KERN_SUCCESS) return STATUS_UNSUCCESSFUL;

    while (!params->has_pid && (service = IOIteratorNext(iterator)))
    {
        USAGE_AND_PAGE usages;
        UINT value;

        /* only a service handle_DeviceMatchingCallback also takes, or the device would get no copy at all */
        usages.UsagePage = get_ioregistry_number_value(service, CFSTR(kIOHIDPrimaryUsagePageKey), &value) ? value : 0;
        usages.Usage = get_ioregistry_number_value(service, CFSTR(kIOHIDPrimaryUsageKey), &value) ? value : 0;

        if (is_joystick_or_gamepad(&usages) &&
            (data = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDReportDescriptorKey), kCFAllocatorDefault, 0)))
        {
            if (CFGetTypeID(data) == CFDataGetTypeID())
                params->has_pid = report_descriptor_has_pid(CFDataGetBytePtr(data), CFDataGetLength(data));
            CFRelease(data);
        }
        IOObjectRelease(service);
    }
    IOObjectRelease(iterator);

    TRACE("vid %04x, pid %04x, has_pid %u.\n", params->vid, params->pid, params->has_pid);
    return STATUS_SUCCESS;
}

NTSTATUS iohid_bus_init(void *args)
{
    CFRunLoopSourceContext context = {.perform = process_report_callback_requests};

    TRACE("args %p\n", args);

    options = args;

    if (!(hid_manager = IOHIDManagerCreate(kCFAllocatorDefault, 0L)))
    {
        ERR("IOHID manager creation failed\n");
        return STATUS_UNSUCCESSFUL;
    }

    bus_thread = pthread_self();
    if (!(request_source = CFRunLoopSourceCreate(kCFAllocatorDefault, 0, &context)))
    {
        ERR("IOHID request source creation failed\n");
        CFRelease(hid_manager);
        return STATUS_UNSUCCESSFUL;
    }

    run_loop = CFRunLoopGetCurrent();

    CFRunLoopAddSource(run_loop, request_source, kCFRunLoopDefaultMode);
    IOHIDManagerSetDeviceMatching(hid_manager, NULL);
    IOHIDManagerRegisterDeviceMatchingCallback(hid_manager, handle_DeviceMatchingCallback, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(hid_manager, handle_RemovalCallback, NULL);
    IOHIDManagerScheduleWithRunLoop(hid_manager, run_loop, kCFRunLoopDefaultMode);
    return STATUS_SUCCESS;
}

NTSTATUS iohid_bus_wait(void *args)
{
    struct bus_event *result = args;
    CFRunLoopRunResult ret;

    /* cleanup previously returned event */
    bus_event_cleanup(result);

    do
    {
        if (bus_event_queue_pop(&event_queue, result)) return STATUS_PENDING;
        pthread_mutex_lock(&iohid_cs);
        ret = CFRunLoopRunInMode(kCFRunLoopDefaultMode, 10, TRUE);
        pthread_mutex_unlock(&iohid_cs);
    } while (ret != kCFRunLoopRunStopped);

    TRACE("IOHID main loop exiting\n");

    pthread_mutex_lock(&request_mutex);
    CFRunLoopSourceInvalidate(request_source);
    CFRelease(request_source);
    request_source = NULL;
    pthread_mutex_unlock(&request_mutex);

    pthread_mutex_lock(&iohid_cs);
    process_report_callback_requests(NULL);
    pthread_mutex_unlock(&iohid_cs);

    bus_event_queue_destroy(&event_queue);
    IOHIDManagerRegisterDeviceMatchingCallback(hid_manager, NULL, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(hid_manager, NULL, NULL);
    CFRelease(hid_manager);
    return STATUS_SUCCESS;
}

NTSTATUS iohid_bus_stop(void *args)
{
    if (!run_loop) return STATUS_SUCCESS;

    IOHIDManagerUnscheduleFromRunLoop(hid_manager, run_loop, kCFRunLoopDefaultMode);
    CFRunLoopStop(run_loop);
    return STATUS_SUCCESS;
}

#else

NTSTATUS iohid_bus_init(void *args)
{
    WARN("IOHID support not compiled in!\n");
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS iohid_bus_wait(void *args)
{
    WARN("IOHID support not compiled in!\n");
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS iohid_bus_stop(void *args)
{
    WARN("IOHID support not compiled in!\n");
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS iohid_device_has_pid(void *args)
{
    struct iohid_device_has_pid_params *params = args;
    params->has_pid = FALSE;
    return STATUS_NOT_IMPLEMENTED;
}

#endif /* __APPLE__ */
