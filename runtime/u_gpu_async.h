/* u_gpu_async.h — bridges WebGPU async readback to U's fiber scheduler.
 *
 * A +R(GPU) dispatch is a T +A pending value: instead of BLOCKING on a poll
 * loop (wgpuDevicePoll in a while), the dispatch becomes a fiber FRAME whose
 * run() function is stepped cooperatively by U's ready-queue scheduler. Each
 * step polls the device once; while the mapAsync callback has not fired the
 * frame stays U_FIBER_SUSPENDED (re-queued, other fibers run); when the
 * callback fires the frame copies out the result, marks U_FIBER_DONE, and the
 * awaiting fiber resumes. This is the real +A lowering — the GPU dispatch
 * suspends a coroutine rather than blocking a thread, exactly like fetch().
 *
 * Requires the WebGPU host (webgpu.h + wgpu.h) — only included when compiling a
 * +R(GPU) program (transpile_gpu path), never in the default CPU build.
 */
#ifndef U_GPU_ASYNC_H
#define U_GPU_ASYNC_H
#include "webgpu.h"
#include "wgpu.h"
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>

/* The fiber frame prefix MUST match UGenericFrame (u_runtime.h):
   header, parent, resume_point, status. We can't include u_runtime.h here
   (circular), so we mirror the prefix — the "common initial sequence" trick
   the scheduler already relies on. URcHeader is one int32 refcount + type. */
typedef struct { int32_t rc; int32_t type_id; } UGpuRcHeader;

typedef struct UGpuMapFrame {
    UGpuRcHeader header;
    void*   parent;
    int32_t resume_point;
    int32_t status;          /* 0 = SUSPENDED, 1 = DONE (matches U_FIBER_*) */
    /* GPU-specific state below the common prefix */
    WGPUInstance inst;
    WGPUDevice   device;
    WGPUBuffer   read_buf;
    int32_t*     out;        /* result array (owned; filled on completion) */
    uint32_t     n;
    size_t       bytes;
    int          mapped;     /* set by the mapAsync callback */
} UGpuMapFrame;

static void u_gpu_map_on_ready(WGPUMapAsyncStatus st, WGPUStringView msg,
                               void* u1, void* u2) {
    ((UGpuMapFrame*)u1)->mapped = 1; (void)st; (void)msg; (void)u2;
}

/* One scheduler step: poll the device; if the readback has landed, copy it out
   and mark DONE. Returns U's fiber status (0 suspended / 1 done). Signature
   matches UFiberRunFn (int32_t (*)(void*)). */
static inline int32_t u_gpu_map_step(void* frame_raw) {
    UGpuMapFrame* f = (UGpuMapFrame*)frame_raw;
    if (f->status == 1) return 1;
    wgpuDevicePoll(f->device, false, NULL);      /* non-blocking poll */
    wgpuInstanceProcessEvents(f->inst);
    if (f->mapped) {
        const int32_t* m = (const int32_t*)wgpuBufferGetConstMappedRange(
            f->read_buf, 0, f->bytes);
        memcpy(f->out, m, f->bytes);
        wgpuBufferUnmap(f->read_buf);
        f->status = 1;                            /* U_FIBER_DONE */
    }
    return f->status;
}

/* Kick off a GPU map dispatch and return a pending frame (a T +A value). Does
   NOT block: it submits the work + requests the async map, then hands back a
   frame the scheduler will drive via u_gpu_map_step. The caller (auto-await)
   pushes it on the ready queue and reads f->out once the frame is DONE. */
static inline UGpuMapFrame* u_gpu_map_dispatch(
        WGPUInstance inst, WGPUDevice device, WGPUQueue queue,
        const char* wgsl, const int32_t* input, uint32_t n) {
    UGpuMapFrame* f = (UGpuMapFrame*)calloc(1, sizeof(UGpuMapFrame));
    f->header.rc = 1;
    f->inst = inst; f->device = device;
    f->n = n; f->bytes = (size_t)n * sizeof(int32_t);
    f->out = (int32_t*)malloc(f->bytes);

    WGPUStringView code; code.data = wgsl; code.length = strlen(wgsl);
    WGPUShaderSourceWGSL src; memset(&src, 0, sizeof(src));
    src.chain.sType = WGPUSType_ShaderSourceWGSL; src.code = code;
    WGPUShaderModuleDescriptor smd; memset(&smd, 0, sizeof(smd));
    smd.nextInChain = &src.chain;
    WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device, &smd);

    WGPUBufferDescriptor ind; memset(&ind, 0, sizeof(ind));
    ind.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst; ind.size = f->bytes;
    WGPUBuffer inb = wgpuDeviceCreateBuffer(device, &ind);
    wgpuQueueWriteBuffer(queue, inb, 0, input, f->bytes);
    WGPUBufferDescriptor outd; memset(&outd, 0, sizeof(outd));
    outd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc; outd.size = f->bytes;
    WGPUBuffer outb = wgpuDeviceCreateBuffer(device, &outd);
    WGPUBufferDescriptor rdd; memset(&rdd, 0, sizeof(rdd));
    rdd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst; rdd.size = f->bytes;
    f->read_buf = wgpuDeviceCreateBuffer(device, &rdd);

    WGPUBindGroupLayoutEntry bgle[2]; memset(bgle, 0, sizeof(bgle));
    bgle[0].binding = 0; bgle[0].visibility = WGPUShaderStage_Compute;
    bgle[0].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    bgle[1].binding = 1; bgle[1].visibility = WGPUShaderStage_Compute;
    bgle[1].buffer.type = WGPUBufferBindingType_Storage;
    WGPUBindGroupLayoutDescriptor bgld; memset(&bgld, 0, sizeof(bgld));
    bgld.entryCount = 2; bgld.entries = bgle;
    WGPUBindGroupLayout bgl = wgpuDeviceCreateBindGroupLayout(device, &bgld);
    WGPUBindGroupEntry bge[2]; memset(bge, 0, sizeof(bge));
    bge[0].binding = 0; bge[0].buffer = inb;  bge[0].size = f->bytes;
    bge[1].binding = 1; bge[1].buffer = outb; bge[1].size = f->bytes;
    WGPUBindGroupDescriptor bgd; memset(&bgd, 0, sizeof(bgd));
    bgd.layout = bgl; bgd.entryCount = 2; bgd.entries = bge;
    WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &bgd);

    WGPUPipelineLayoutDescriptor pld; memset(&pld, 0, sizeof(pld));
    pld.bindGroupLayoutCount = 1; pld.bindGroupLayouts = &bgl;
    WGPUPipelineLayout pl = wgpuDeviceCreatePipelineLayout(device, &pld);
    WGPUComputePipelineDescriptor cpd; memset(&cpd, 0, sizeof(cpd));
    cpd.layout = pl; cpd.compute.module = mod;
    WGPUStringView ep; ep.data = "main"; ep.length = 4; cpd.compute.entryPoint = ep;
    WGPUComputePipeline pipe = wgpuDeviceCreateComputePipeline(device, &cpd);

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(device, NULL);
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, NULL);
    wgpuComputePassEncoderSetPipeline(pass, pipe);
    wgpuComputePassEncoderSetBindGroup(pass, 0, bg, 0, NULL);
    wgpuComputePassEncoderDispatchWorkgroups(pass, (n + 63u) / 64u, 1, 1);
    wgpuComputePassEncoderEnd(pass);
    wgpuCommandEncoderCopyBufferToBuffer(enc, outb, 0, f->read_buf, 0, f->bytes);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(queue, 1, &cmd);

    /* request the async readback; the callback sets f->mapped. NON-BLOCKING —
       we return the pending frame immediately. */
    WGPUBufferMapCallbackInfo mci; memset(&mci, 0, sizeof(mci));
    mci.mode = WGPUCallbackMode_AllowProcessEvents;
    mci.callback = u_gpu_map_on_ready; mci.userdata1 = f;
    wgpuBufferMapAsync(f->read_buf, WGPUMapMode_Read, 0, f->bytes, mci);

    f->status = 0;   /* U_FIBER_SUSPENDED — scheduler will drive it */
    return f;
}

#endif /* U_GPU_ASYNC_H */
