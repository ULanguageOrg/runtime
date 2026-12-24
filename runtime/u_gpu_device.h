/*
 * u_gpu_device.h — the process-wide WebGPU device.
 *
 * Two users share it: the ML engine's kernel library (ml/u_gpu.h) and the
 * host dispatch the compiler emits for +R(GPU) .map() (transpile_gpu), which
 * calls u_gpu_instance() / u_gpu_device() / u_gpu_queue().
 *
 * Without U_GPU_ENABLED this header only defines those three accessors as
 * NULL-returning stubs, so ordinary programs compile with plain gcc and link
 * nothing.  With U_GPU_ENABLED it includes webgpu.h and wgpu.h (wgpu-native;
 * add -I to the directory holding them) and acquires a real device on first
 * use:
 *
 *     gcc -DU_GPU_ENABLED -I$WGPU prog.c -L$WGPU -lwgpu_native ...
 *
 * Acquisition is synchronous: the adapter and device requests are driven to
 * completion with wgpuInstanceProcessEvents.  The device is created with the
 * adapter's own limits, not WebGPU's defaults, because the default 128 MiB
 * storage-binding limit is smaller than one LM-head matrix of a mid-sized
 * model.  Validation errors arrive through the uncaptured-error callback and
 * are counted; u_gpu_error_count() lets a caller (and the tests) see that a
 * dispatch was rejected instead of silently returning garbage.
 *
 * Environment: U_GPU_DISABLE=1 makes acquisition fail on purpose, so a
 * binary built with GPU support can be forced onto the CPU path without a
 * rebuild.  (Falsy by default: unset means "use the GPU if there is one".)
 */
#ifndef U_GPU_DEVICE_H
#define U_GPU_DEVICE_H

#ifdef U_GPU_ENABLED

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include "webgpu.h"
#include "wgpu.h"

typedef struct UGPUDevice {
    WGPUInstance instance;
    WGPUAdapter  adapter;
    WGPUDevice   device;
    WGPUQueue    queue;
    int          tried;            /* acquisition attempted (once per process) */
    int          ok;               /* device usable */
    char         name[256];        /* adapter description, for logs */
    WGPUBackendType backend;
    uint64_t     max_binding;      /* maxStorageBufferBindingSize */
    uint64_t     max_buffer;       /* maxBufferSize */
    uint32_t     max_groups;       /* maxComputeWorkgroupsPerDimension */
    int          n_errors;         /* uncaptured errors seen so far */
    char         last_error[512];
    pthread_mutex_t mu;            /* serialises every queue submission */
} UGPUDevice;

static UGPUDevice _u_gpudev = { .mu = PTHREAD_MUTEX_INITIALIZER };

static inline void _u_gpu_sv_copy(char* dst, size_t cap, WGPUStringView sv) {
    size_t n = 0;
    if (sv.data) n = (sv.length == WGPU_STRLEN) ? strlen(sv.data) : sv.length;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, sv.data, n);
    dst[n] = '\0';
}

static void _u_gpu_on_error(WGPUDevice const* d, WGPUErrorType type,
                            WGPUStringView msg, void* u1, void* u2) {
    (void)d; (void)u1; (void)u2;
    _u_gpudev.n_errors++;
    _u_gpu_sv_copy(_u_gpudev.last_error, sizeof _u_gpudev.last_error, msg);
    if (getenv("U_GPU_VERBOSE"))
        fprintf(stderr, "[gpu] error %d: %s\n", (int)type, _u_gpudev.last_error);
}

static void _u_gpu_on_lost(WGPUDevice const* d, WGPUDeviceLostReason r,
                           WGPUStringView msg, void* u1, void* u2) {
    (void)d; (void)u1; (void)u2;
    /* Destroyed is the normal end of a released device; anything else
       means every later dispatch would fail, so stop offering the GPU. */
    if (r != WGPUDeviceLostReason_Destroyed) {
        _u_gpudev.ok = 0;
        _u_gpu_sv_copy(_u_gpudev.last_error, sizeof _u_gpudev.last_error, msg);
    }
}

typedef struct { int done; WGPURequestAdapterStatus st; WGPUAdapter a; } _UGPUAdReq;
typedef struct { int done; WGPURequestDeviceStatus  st; WGPUDevice  d; } _UGPUDevReq;

static void _u_gpu_on_adapter(WGPURequestAdapterStatus st, WGPUAdapter a,
                              WGPUStringView m, void* u1, void* u2) {
    (void)m; (void)u2;
    _UGPUAdReq* r = (_UGPUAdReq*)u1; r->st = st; r->a = a; r->done = 1;
}
static void _u_gpu_on_device(WGPURequestDeviceStatus st, WGPUDevice d,
                             WGPUStringView m, void* u1, void* u2) {
    (void)m; (void)u2;
    _UGPUDevReq* r = (_UGPUDevReq*)u1; r->st = st; r->d = d; r->done = 1;
}

/* Acquire the device once.  Returns 1 if a device is available. */
static inline int u_gpu_device_open(void) {
    if (_u_gpudev.tried) return _u_gpudev.ok;
    pthread_mutex_lock(&_u_gpudev.mu);
    if (_u_gpudev.tried) { pthread_mutex_unlock(&_u_gpudev.mu); return _u_gpudev.ok; }
    _u_gpudev.tried = 1;
    const char* off = getenv("U_GPU_DISABLE");
    if (off && *off && strcmp(off, "0") != 0) goto out;

    _u_gpudev.instance = wgpuCreateInstance(NULL);
    if (!_u_gpudev.instance) goto out;

    WGPURequestAdapterOptions ao = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    ao.powerPreference = WGPUPowerPreference_HighPerformance;
    _UGPUAdReq ar = {0};
    WGPURequestAdapterCallbackInfo aci = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    aci.mode = WGPUCallbackMode_AllowProcessEvents;
    aci.callback = _u_gpu_on_adapter; aci.userdata1 = &ar;
    wgpuInstanceRequestAdapter(_u_gpudev.instance, &ao, aci);
    while (!ar.done) wgpuInstanceProcessEvents(_u_gpudev.instance);
    if (ar.st != WGPURequestAdapterStatus_Success || !ar.a) goto out;
    _u_gpudev.adapter = ar.a;

    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(ar.a, &info) == WGPUStatus_Success) {
        char dev[160], desc[90];
        _u_gpu_sv_copy(dev, sizeof dev, info.device);
        _u_gpu_sv_copy(desc, sizeof desc, info.description);
        snprintf(_u_gpudev.name, sizeof _u_gpudev.name, "%s%s%s",
                 dev, *desc ? " / " : "", desc);
        _u_gpudev.backend = info.backendType;
        wgpuAdapterInfoFreeMembers(info);
    }

    WGPULimits lim = WGPU_LIMITS_INIT;
    if (wgpuAdapterGetLimits(ar.a, &lim) != WGPUStatus_Success) goto out;
    _u_gpudev.max_binding = lim.maxStorageBufferBindingSize;
    _u_gpudev.max_buffer  = lim.maxBufferSize;
    _u_gpudev.max_groups  = lim.maxComputeWorkgroupsPerDimension;

    WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
    dd.requiredLimits = &lim;
    dd.uncapturedErrorCallbackInfo.callback = _u_gpu_on_error;
    dd.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowProcessEvents;
    dd.deviceLostCallbackInfo.callback = _u_gpu_on_lost;
    _UGPUDevReq dr = {0};
    WGPURequestDeviceCallbackInfo dci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dci.mode = WGPUCallbackMode_AllowProcessEvents;
    dci.callback = _u_gpu_on_device; dci.userdata1 = &dr;
    wgpuAdapterRequestDevice(ar.a, &dd, dci);
    while (!dr.done) wgpuInstanceProcessEvents(_u_gpudev.instance);
    if (dr.st != WGPURequestDeviceStatus_Success || !dr.d) goto out;
    _u_gpudev.device = dr.d;
    _u_gpudev.queue  = wgpuDeviceGetQueue(dr.d);
    _u_gpudev.ok = _u_gpudev.queue != NULL;
out:
    pthread_mutex_unlock(&_u_gpudev.mu);
    return _u_gpudev.ok;
}

/* Block until *flag is set by a callback, driving the device meanwhile. */
static inline void u_gpu_wait(volatile int* flag) {
    while (!*flag) {
        wgpuDevicePoll(_u_gpudev.device, 1, NULL);
        wgpuInstanceProcessEvents(_u_gpudev.instance);
    }
}

static inline int         u_gpu_error_count(void) { return _u_gpudev.n_errors; }
static inline const char* u_gpu_last_error(void)  { return _u_gpudev.last_error; }
static inline const char* u_gpu_adapter_name(void) {
    return u_gpu_device_open() ? _u_gpudev.name : "";
}

/* The accessors codegen emits for +R(GPU) host dispatch. */
static inline WGPUInstance u_gpu_instance(void) { return u_gpu_device_open() ? _u_gpudev.instance : NULL; }
static inline WGPUDevice   u_gpu_device(void)   { return u_gpu_device_open() ? _u_gpudev.device   : NULL; }
static inline WGPUQueue    u_gpu_queue(void)    { return u_gpu_device_open() ? _u_gpudev.queue    : NULL; }

#else  /* !U_GPU_ENABLED */

/* No GPU support compiled in: the accessors exist so emitted code links,
   and they say "no device". */
static inline void* u_gpu_instance(void) { return (void*)0; }
static inline void* u_gpu_device(void)   { return (void*)0; }
static inline void* u_gpu_queue(void)    { return (void*)0; }
static inline int   u_gpu_device_open(void) { return 0; }

#endif /* U_GPU_ENABLED */
#endif /* U_GPU_DEVICE_H */
