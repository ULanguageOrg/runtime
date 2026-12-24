/* u_gpu_flat.h — persistent contiguous WebGPU storage for scalar U lists.
 * Included after u_runtime's list/cleanup definitions and u_gpu_device.h.
 * Device records have no host element pointers; explicit copies cross domains.
 */
#ifndef U_GPU_FLAT_H
#define U_GPU_FLAT_H

#ifdef U_GPU_ENABLED

static inline void u_gpu_flat_buffer_destroy(void* value) {
    if (!value) return;
    WGPUBuffer buffer = (WGPUBuffer)value;
    wgpuBufferDestroy(buffer);
    wgpuBufferRelease(buffer);
}

static inline uint64_t u_gpu_flat_bytes(int32_t count, size_t stride) {
    if (count < 0 || (stride != 1 && stride != 2 && stride != 4 && stride != 8))
        u_safety_fail("invalid GPU/Flat scalar layout");
    uint64_t bytes = (uint64_t)(uint32_t)count * stride;
    uint64_t padded = bytes ? (bytes + 3u) & ~UINT64_C(3) : 4u;
    WGPUDevice device = u_gpu_device();
    WGPULimits limits = WGPU_LIMITS_INIT;
    if (!device || wgpuDeviceGetLimits(device,&limits) != WGPUStatus_Success)
        u_safety_fail("GPU/Flat requires an available WebGPU device");
    if (padded > SIZE_MAX || padded > limits.maxBufferSize ||
        padded > limits.maxStorageBufferBindingSize)
        u_safety_fail("GPU/Flat buffer exceeds device limits");
    return padded;
}

static inline void* u_gpu_flat_upload(void* value, size_t stride) {
    UListGeneric* source = (UListGeneric*)value;
    if (!source || source->_slab.slab_count < 0 || source->_slab.stride != stride)
        u_safety_fail("GPU/Flat upload requires matching host list storage");
    uint64_t bytes = u_gpu_flat_bytes(source->_slab.count,stride);
    UPyCleanup* guard = u_py_cleanup_push(u_list_request_destroy,NULL);
    UListGeneric* result = (UListGeneric*)u_list_alloc_record(sizeof(*result));
    guard->context = result;
    result->_slab = (UList){.slab_count=-1, .count=source->_slab.count,
                           .capacity=source->_slab.count, .stride=(uint16_t)stride,
                           .init_elems=4, .is_flat=true};
    WGPUBufferDescriptor descriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
    descriptor.size = bytes;
    descriptor.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
    descriptor.mappedAtCreation = true;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(u_gpu_device(),&descriptor);
    if (!buffer) u_safety_fail("GPU/Flat buffer allocation failed");
    result->device_data = (void*)buffer;
    result->device_destroy = u_gpu_flat_buffer_destroy;
    uint8_t* mapped = (uint8_t*)wgpuBufferGetMappedRange(buffer,0,(size_t)bytes);
    if (!mapped) u_safety_fail("GPU/Flat upload mapping failed");
    memset(mapped,0,(size_t)bytes);
    for (int32_t index=0; index<source->_slab.count; ++index) {
        const void* element = ulist_get_ptr(&source->_slab,index);
        if (!element) u_safety_fail("invalid GPU/Flat host source");
        memcpy(mapped+(size_t)index*stride,element,stride);
    }
    wgpuBufferUnmap(buffer);
    guard->context = NULL;
    u_py_cleanup_leave(&guard);
    return result;
}

typedef struct {
    WGPUBuffer buffer;
    WGPUCommandEncoder encoder;
    WGPUCommandBuffer command;
    volatile int done;
    bool mapped;
} UGPUFlatReadback;

static inline void u_gpu_flat_readback_finish(void* value) {
    UGPUFlatReadback* transfer = (UGPUFlatReadback*)value;
    if (!transfer) return;
    if (transfer->buffer) {
        if (transfer->mapped) wgpuBufferUnmap(transfer->buffer);
        wgpuBufferDestroy(transfer->buffer);
        wgpuBufferRelease(transfer->buffer);
    }
    if (transfer->command) wgpuCommandBufferRelease(transfer->command);
    if (transfer->encoder) wgpuCommandEncoderRelease(transfer->encoder);
    free(transfer);
}

static void u_gpu_flat_mapped(WGPUMapAsyncStatus status, WGPUStringView message,
                              void* value, void* unused) {
    UGPUFlatReadback* transfer = (UGPUFlatReadback*)value;
    transfer->mapped = status == WGPUMapAsyncStatus_Success;
    transfer->done = 1;
    (void)message; (void)unused;
}

static inline void* u_gpu_flat_download(void* value, size_t stride) {
    UListGeneric* source = (UListGeneric*)value;
    if (!source || source->_slab.slab_count != -1 || source->_slab.stride != stride ||
        !source->device_data || source->device_destroy != u_gpu_flat_buffer_destroy)
        u_safety_fail("GPU/Flat download requires matching device storage");
    uint64_t bytes = u_gpu_flat_bytes(source->_slab.count,stride);
    UPyCleanup* result_guard = u_py_cleanup_push(u_list_request_destroy,NULL);
    UListGeneric* result = (UListGeneric*)u_list_alloc_record(sizeof(*result));
    result_guard->context = result;
    if (!ulist_init_flat(&result->_slab,(uint16_t)stride,source->_slab.count))
        u_safety_fail("GPU/Flat download host allocation failed");
    result->_slab.count = source->_slab.count;
    UPyCleanup* guard = u_py_cleanup_push(u_gpu_flat_readback_finish,NULL);
    UGPUFlatReadback* transfer = (UGPUFlatReadback*)calloc(1,sizeof(*transfer));
    if (!transfer) u_safety_fail("GPU/Flat readback allocation failed");
    guard->context = transfer;
    WGPUBufferDescriptor descriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
    descriptor.size = bytes;
    descriptor.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    transfer->buffer = wgpuDeviceCreateBuffer(u_gpu_device(),&descriptor);
    if (!transfer->buffer) u_safety_fail("GPU/Flat staging allocation failed");
    transfer->encoder = wgpuDeviceCreateCommandEncoder(u_gpu_device(),NULL);
    if (!transfer->encoder) u_safety_fail("GPU/Flat encoder allocation failed");
    wgpuCommandEncoderCopyBufferToBuffer(transfer->encoder,(WGPUBuffer)source->device_data,
                                        0,transfer->buffer,0,bytes);
    transfer->command = wgpuCommandEncoderFinish(transfer->encoder,NULL);
    if (!transfer->command) u_safety_fail("GPU/Flat command allocation failed");
    wgpuQueueSubmit(u_gpu_queue(),1,&transfer->command);
    WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowProcessEvents;
    callback.callback = u_gpu_flat_mapped;
    callback.userdata1 = transfer;
    wgpuBufferMapAsync(transfer->buffer,WGPUMapMode_Read,0,(size_t)bytes,callback);
    u_gpu_wait(&transfer->done);
    if (!transfer->mapped) u_safety_fail("GPU/Flat readback mapping failed");
    const void* mapped = wgpuBufferGetConstMappedRange(transfer->buffer,0,(size_t)bytes);
    if (!mapped) u_safety_fail("GPU/Flat readback range failed");
    size_t payload = (size_t)source->_slab.count*stride;
    if (payload) memcpy(result->_slab.slab_data[0],mapped,payload);
    u_py_cleanup_leave(&guard);
    result_guard->context = NULL;
    u_py_cleanup_leave(&result_guard);
    return result;
}

#endif /* U_GPU_ENABLED */
#endif /* U_GPU_FLAT_H */
