// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up libusb (made_up_libusb.h): the functions that runtime/ios/usb calls.
#include "made_up_libusb.h"

#include <libusb.h>

#include <cstdlib>
#include <cstring>

MadeUpUsb g_usb;
struct libusb_device { int unused; };
struct libusb_device_handle { int unused; };
static libusb_device s_device;
static libusb_device_handle s_handle;
libusb_device* MadeUpUsb_Device() { return &s_device; }

static bool s_claimed[8], s_detached[8];
static int Call(const char* what, int i) { return g_usb.calls.push_back(std::string(what) + " " + std::to_string(i)), 0; }

extern "C" {
int LIBUSB_CALL libusb_init(libusb_context**) { return LIBUSB_ERROR_NOT_SUPPORTED; }
int LIBUSB_CALLV libusb_set_option(libusb_context*, enum libusb_option, ...) { return 0; }
void LIBUSB_CALL libusb_exit(libusb_context*) {}
void LIBUSB_CALL libusb_interrupt_event_handler(libusb_context*) {}
int LIBUSB_CALL libusb_handle_events_timeout_completed(libusb_context*, struct timeval*, int*) { return 0; }
ssize_t LIBUSB_CALL libusb_get_device_list(libusb_context*, libusb_device***) { return LIBUSB_ERROR_NOT_SUPPORTED; }
void LIBUSB_CALL libusb_free_device_list(libusb_device**, int) {}
const char* LIBUSB_CALL libusb_error_name(int) { return "made up"; }
const char* LIBUSB_CALL libusb_strerror(int) { return "made up"; }
libusb_device* LIBUSB_CALL libusb_ref_device(libusb_device* d) { return d; }
void LIBUSB_CALL libusb_unref_device(libusb_device*) {}
uint8_t LIBUSB_CALL libusb_get_bus_number(libusb_device*) { return 3; }
uint8_t LIBUSB_CALL libusb_get_device_address(libusb_device*) { return 7; }
int LIBUSB_CALL libusb_get_device_descriptor(libusb_device*, struct libusb_device_descriptor* d)
{
    *d = {};
    d->idVendor = g_usb.vendor, d->idProduct = g_usb.product, d->bNumConfigurations = 1;
    return 0;
}
int LIBUSB_CALL libusb_get_config_descriptor(libusb_device*, uint8_t, struct libusb_config_descriptor** c)
{
    *c = (libusb_config_descriptor*)calloc(1, sizeof(libusb_config_descriptor));
    (*c)->bNumInterfaces = (uint8_t)g_usb.interfaces;
    return 0;
}
void LIBUSB_CALL libusb_free_config_descriptor(struct libusb_config_descriptor* c) { free(c); }
int LIBUSB_CALL libusb_open(libusb_device*, libusb_device_handle** h)
{
    if (g_usb.openFails) return g_usb.openFails;
    g_usb.calls.push_back("open");
    *h = &s_handle;
    return 0;
}
void LIBUSB_CALL libusb_close(libusb_device_handle*) { g_usb.calls.push_back("close"); }
int LIBUSB_CALL libusb_get_configuration(libusb_device_handle*, int* c) { return *c = 0; }
int LIBUSB_CALL libusb_set_configuration(libusb_device_handle*, int) { return 0; }
int LIBUSB_CALL libusb_set_interface_alt_setting(libusb_device_handle*, int, int) { return 0; }
int LIBUSB_CALL libusb_detach_kernel_driver(libusb_device_handle*, int i)
{
    if (g_usb.detachFails) return g_usb.detachFails;
    if (!g_usb.systemDriver || s_detached[i]) return LIBUSB_ERROR_NOT_FOUND;
    s_detached[i] = true;
    return Call("detach", i);
}
int LIBUSB_CALL libusb_attach_kernel_driver(libusb_device_handle*, int i)
{
    if (s_claimed[i]) return LIBUSB_ERROR_BUSY;   // (as Linux: not while we have the interface)
    s_detached[i] = false;
    return Call("attach", i);
}
int LIBUSB_CALL libusb_claim_interface(libusb_device_handle*, int i)
{
    if (g_usb.claimFails) return g_usb.claimFails;
    s_claimed[i] = true;
    return Call("claim", i);
}
int LIBUSB_CALL libusb_release_interface(libusb_device_handle*, int i)
{
    if (!s_claimed[i]) return LIBUSB_ERROR_NOT_FOUND;
    s_claimed[i] = false;
    return Call("release", i);
}
struct libusb_transfer* LIBUSB_CALL libusb_alloc_transfer(int) { return nullptr; }
int LIBUSB_CALL libusb_submit_transfer(struct libusb_transfer*) { return LIBUSB_ERROR_NOT_SUPPORTED; }
int LIBUSB_CALL libusb_cancel_transfer(struct libusb_transfer*) { return LIBUSB_ERROR_NOT_FOUND; }
int LIBUSB_CALL libusb_control_transfer(libusb_device_handle*, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char*, uint16_t, unsigned int)
{
    return LIBUSB_ERROR_NOT_SUPPORTED;
}
}
