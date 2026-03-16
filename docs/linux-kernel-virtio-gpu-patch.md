# Linux Kernel Patch Plan: virtio-gpu for Gunyah Protected VMs

## Problem Statement

In Gunyah protected VMs, guest RAM is split into two regions:

- **LEND'd memory** (0x80000000 - 0x278000000): Executable by guest, but
  **host-inaccessible** after VM_START. The host process (QEMU) gets SIGBUS
  if it tries to read/write this memory.
- **SHARE'd memory** (0x278000000 - 0x280000000): Accessible by both host and
  guest, but **non-executable** by guest. Used as the restricted-DMA/swiotlb
  bounce buffer pool (128 MB).

The virtio-gpu driver allocates framebuffer and resource backing pages from
normal guest RAM (shmem/tmpfs pages → LEND'd memory). When it sends
`RESOURCE_ATTACH_BACKING` to the host, it includes the physical addresses of
these pages. The host (QEMU) then tries to read/write those pages for display
scanout and transfer operations — triggering LEND MMIO faults because the
host cannot access LEND'd memory.

### Why Virtqueue Transport Is Fine

The virtqueue rings (descriptor, avail, used) and command buffers are allocated
via the DMA API (`dma_alloc_coherent`) because QEMU forces
`VIRTIO_F_ACCESS_PLATFORM`. The guest kernel routes these through the
restricted-DMA pool (SHARE'd memory). So virtqueue communication works.

### Why Resource Backing Pages Are Not Fine

Resource backing pages are allocated via `drm_gem_shmem_create()` which uses
`shmem_read_mapping_page()` — standard tmpfs page allocation from normal RAM
(LEND'd). These pages are NOT allocated through the DMA API.

The driver does call `dma_map_sgtable()` on these pages (when `use_dma_api`
is true, which it is with ACCESS_PLATFORM). With restricted-DMA, this creates
swiotlb bounce buffers in SHARE'd memory. However:

1. The bounce buffer is a **snapshot copy** — guest writes to the original
   shmem pages (LEND'd) are not reflected in the bounce buffer
2. Bounce buffers consume the limited 128 MB swiotlb pool
3. Long-lived mappings (framebuffer lifetime) are not what swiotlb is
   designed for

### The Fault Chain

```
Guest: virtio_gpu_object_create()
  → drm_gem_shmem_create()          # pages from tmpfs (LEND'd RAM)
  → virtio_gpu_object_shmem_init()  # builds mem_entry[] with GPAs
  → RESOURCE_ATTACH_BACKING         # sends GPAs to host via virtqueue

Host (QEMU): virtio_gpu_create_mapping_iov()
  → dma_memory_map(addr)            # addr is in LEND'd region
  → host reads pixel data           # SIGBUS / LEND MMIO fault
```

## Solution: Allocate Backing Pages from DMA Coherent Pool

Replace shmem page allocation with `dma_alloc_coherent()` for virtio-gpu
resources when the device uses a restricted-DMA pool. This places backing
pages directly in SHARE'd memory, so the host can access them without faults.

### Kernel Source Files to Modify

All paths relative to `drivers/gpu/drm/virtio/`:

#### 1. `virtgpu_drv.h` — Add DMA allocation tracking fields

Add fields to `struct virtio_gpu_object` (or a new substructure) to track
DMA coherent allocations:

```c
/* Add to struct virtio_gpu_object or virtio_gpu_object_shmem */
struct {
    void *dma_vaddr;        /* CPU virtual address from dma_alloc_coherent */
    dma_addr_t dma_handle;  /* DMA/bus address */
    size_t dma_size;        /* allocation size */
    bool use_dma_pool;      /* true if allocated from DMA pool */
} dma_backing;
```

Add a helper to detect restricted-DMA mode:

```c
static inline bool virtio_gpu_uses_restricted_dma(struct virtio_gpu_device *vgdev)
{
    /* ACCESS_PLATFORM is set AND device has a restricted-dma-pool */
    return !virtio_has_dma_quirk(vgdev->vdev) &&
           device_get_dma_attr(vgdev->vdev->dev.parent) == DEV_DMA_COHERENT;
    /* Alternative: check if swiotlb is active for this device */
}
```

> **Note**: The exact detection method may vary. Options include:
> - Checking for `VIRTIO_F_ACCESS_PLATFORM` feature
> - Checking `dev->dma_coherent`
> - Checking if the device has a `memory-region` DT property
> - Simply checking `!virtio_has_dma_quirk(vdev)` (use_dma_api path)
>
> For a targeted Gunyah patch, a simple Kconfig option or module parameter
> (`virtio_gpu.force_dma_alloc=1`) may be the most practical approach.

#### 2. `virtgpu_object.c` — Replace page allocation with DMA coherent

**Function: `virtio_gpu_object_create()`**

Currently:
```c
bo->base = drm_gem_shmem_create(vgdev->ddev, params->size);
```

**Modification**: When restricted-DMA is active, allocate the backing memory
via `dma_alloc_coherent()` instead of shmem:

```c
if (virtio_gpu_uses_restricted_dma(vgdev)) {
    /* Allocate from restricted-DMA pool (SHARE'd memory) */
    bo->dma_backing.dma_size = PAGE_ALIGN(params->size);
    bo->dma_backing.dma_vaddr = dma_alloc_coherent(
        vgdev->vdev->dev.parent,
        bo->dma_backing.dma_size,
        &bo->dma_backing.dma_handle,
        GFP_KERNEL);
    if (!bo->dma_backing.dma_vaddr) {
        ret = -ENOMEM;
        goto err_free;
    }
    bo->dma_backing.use_dma_pool = true;

    /* Still need a GEM object for DRM framework */
    /* Use drm_gem_private_object_init() or drm_gem_object_init()
       with the DMA pages instead of shmem */
}
```

**Function: `virtio_gpu_object_shmem_init()`**

Currently builds mem_entry array from shmem pages. Modify to use DMA address
when `use_dma_pool` is true:

```c
if (bo->dma_backing.use_dma_pool) {
    /* Single contiguous DMA allocation — one mem_entry */
    nents = 1;
    ents = kvmalloc_array(nents, sizeof(struct virtio_gpu_mem_entry),
                          GFP_KERNEL);
    ents[0].addr = cpu_to_le64(bo->dma_backing.dma_handle);
    ents[0].length = cpu_to_le32(bo->dma_backing.dma_size);
    ents[0].padding = 0;

    /* Skip drm_gem_shmem_get_pages_sgt() entirely */
    goto attach;
}
```

This sends the **DMA coherent address** (in SHARE'd region, ~0x278000000) to
the host instead of raw physical addresses from LEND'd memory.

#### 3. `virtgpu_object.c` — Cleanup / free path

**Function: `virtio_gpu_object_free()` or the GEM free callback**

Add cleanup for DMA coherent allocation:

```c
if (bo->dma_backing.use_dma_pool) {
    dma_free_coherent(vgdev->vdev->dev.parent,
                      bo->dma_backing.dma_size,
                      bo->dma_backing.dma_vaddr,
                      bo->dma_backing.dma_handle);
    bo->dma_backing.use_dma_pool = false;
}
```

#### 4. `virtgpu_gem.c` — Dumb buffer mmap

**Function: `virtio_gpu_mode_dumb_create()` and mmap paths**

When `use_dma_pool` is true, the GEM mmap path needs to map the DMA coherent
buffer into userspace, not shmem pages:

```c
/* In the fault handler or mmap implementation */
if (bo->dma_backing.use_dma_pool) {
    /* Map the DMA coherent pages into userspace VMA */
    return dma_mmap_coherent(vgdev->vdev->dev.parent, vma,
                             bo->dma_backing.dma_vaddr,
                             bo->dma_backing.dma_handle,
                             bo->dma_backing.dma_size);
}
```

This ensures that when the guest writes to the framebuffer (via mmap'd
`/dev/dri/card0` or `/dev/fb0`), it writes directly to SHARE'd memory.

#### 5. `virtgpu_vq.c` — Transfer commands (optional optimization)

With DMA coherent backing, `TRANSFER_TO_HOST_2D` / `TRANSFER_FROM_HOST_2D`
should work without modification because the host can now read the backing
pages directly. No changes needed here unless you want to optimize away
unnecessary transfers for virgl 3D mode.

### Memory Budget

With 128 MB swiotlb (SHARE'd region), the budget is:

| Resource            | Size       |
|---------------------|------------|
| Virtqueue rings     | ~64 KB     |
| 1280x800 framebuffer| ~4 MB      |
| Cursor              | ~16 KB     |
| 3D resources (virgl)| varies     |
| **Available**       | **~124 MB**|

For basic display (console + one desktop), 128 MB is sufficient. For heavy
3D workloads, increase `swiotlb-size` to 256 MB or 512 MB.

### Alternative: Simpler Kernel Module Parameter Approach

If modifying the core allocation path is too invasive, a simpler approach:

1. Add a module parameter: `virtio_gpu.dma_coherent_backing=1`
2. Only enable the DMA coherent allocation path when this parameter is set
3. This avoids affecting non-Gunyah VMs

```c
static bool dma_coherent_backing = false;
module_param(dma_coherent_backing, bool, 0444);
MODULE_PARM_DESC(dma_coherent_backing,
    "Allocate resource backing pages from DMA coherent pool "
    "(required for Gunyah protected VMs)");
```

### Build & Test Steps

1. **Get kernel source** for Ubuntu 6.8.0-106-generic:
   ```bash
   apt source linux-image-$(uname -r)
   # or
   git clone --depth 1 -b Ubuntu-6.8.0-106.106 \
       https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble
   ```

2. **Apply the patch** to `drivers/gpu/drm/virtio/`

3. **Build the module only** (no full kernel rebuild needed):
   ```bash
   make -C /lib/modules/$(uname -r)/build M=drivers/gpu/drm/virtio modules
   ```

4. **Test**:
   ```bash
   # Unload existing module
   sudo rmmod virtio_gpu
   # Load patched module with DMA backing enabled
   sudo insmod drivers/gpu/drm/virtio/virtio-gpu.ko dma_coherent_backing=1
   # Check dmesg for +host_visible and no LEND faults
   dmesg | grep -i "drm\|virtio.gpu\|blob"
   ```

5. **Verify VNC display**: Connect to VNC and check if framebuffer is visible

### QEMU Side: No Changes Needed

With this kernel patch, the GPAs in `RESOURCE_ATTACH_BACKING` point to
SHARE'd memory (0x278xxxxxx range). QEMU's `virtio_gpu_create_mapping_iov()`
calls `dma_memory_map()` on these addresses, which translates to an HVA in
the SHARE'd region — fully accessible by the host. The existing Gunyah bounce
buffer workaround in `virtio_gpu_create_mapping_iov()` would detect these
addresses as non-LEND'd and use the normal mapping path.

### Summary

```
BEFORE (broken):
  shmem pages (LEND'd 0x80000000-0x278000000)
    → RESOURCE_ATTACH_BACKING with LEND'd GPAs
    → Host reads LEND'd memory → SIGBUS

AFTER (fixed):
  dma_alloc_coherent pages (SHARE'd 0x278000000-0x280000000)
    → RESOURCE_ATTACH_BACKING with SHARE'd GPAs
    → Host reads SHARE'd memory → works
    → Guest writes to SHARE'd memory → host sees updates immediately
```
