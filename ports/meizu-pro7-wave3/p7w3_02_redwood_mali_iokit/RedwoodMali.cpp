/*
 * RedwoodMali.cpp — XNU-8796 IOKit IOService + IOUserClient for ARM Mali-T880
 * (Midgard v5, GPU_PROD_ID = 0x0880) on Meizu PRO 7 (MT6757CD, MP2) and
 * Meizu MX6 (MT6797, MP4).
 *
 * Ported from upstream HakiOS (`remotes/upstream/mtk:xnu/files/iokit/Kernel/RedwoodMali.cpp`)
 * and adapted cleanly to our `i16-f12` XNU-8796 kernel headers (`MiniIOSurface.h`,
 * `MiniIOMobileFramebufferShow`) and our `bsd/dev/mtk_mali_t880.c` backend:
 *
 *   - Service name: `"RedwoodMali"` (opened by Mesa 25.0.7 Panfrost Midgard v5
 *     `libOSMesa.8.dylib` via `tools/mesa/redwood-drm/redwood_drm.c`).
 *   - Panfrost DRM ioctl selectors `0x09`, `0x40..0x48`, and Redwood extensions
 *     `0x7c..0x7f` via `IOConnectCallStructMethod`.
 *   - Buffer objects mapped page-by-page (4 KB ARM_MALI_LPAE leaves inside XNU's
 *     16 KB pages) into Mali-T880 AS0 4-level page tables.
 *   - Write-combined `IOBufferMemoryDescriptor` for `CREATE_BO`; zero-copy
 *     `MiniIOSurface` import (both normal `s->memory + PAGE_SIZE` and scanout
 *     `s->scanout + 0` pools) with explicit PoC D-cache maintenance for
 *     non-coherent MediaTek MT6757CD (`MALI_COHERENCY_NONE`).
 *   - Synchronous job completion by default (`meizu_mali_sync=1`, matching the
 *     `rwm_async=0 rwm_finish=1` anti-tearing invariant) and fence/syncobj wait
 *     via `kRedwoodWait` (`0x7d`) / `kPanfrostWaitBO` (`0x41`).
 *   - STRICT SAFETY GATE: requires `meizu_mali=1|2` AND `redwood_mali_ready()`.
 *     When `meizu_mali=0` (default), `RedwoodMaliStart()` performs ZERO work
 *     (no lock allocation, no IOService creation, no registry publication).
 *   - Exports strong `RedwoodMaliStart()` and `gMali{Clients,Buffers,Submits,
 *     Failed,Shown}` overriding `bsd/dev/mtk_pro7_registry.c`'s weak defaults.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
#include <os/atomic_private.h>
#include <sys/systm.h>

#include "MiniIOSurface.h"
#include "mtk_mali_t880_iokit_glue.h"

/* =========================================================================
 * Strong Diagnostic Counters & Recent-Allocation Table
 * (Override weak defaults in bsd/dev/mtk_pro7_registry.c)
 * ========================================================================= */

extern "C" {
uint32_t gMaliClients;
uint32_t gMaliBuffers;
uint32_t gMaliSubmits;
uint32_t gMaliFailed;
uint32_t gMaliShown;
struct mali_made gMaliMade[REDWOOD_MALI_MADE_SLOTS];
}

static IOLock * gMaliLock;
static bool     gMaliServiceStarted;

/* =========================================================================
 * RedwoodMali IOService
 * ========================================================================= */

class RedwoodMali : public IOService
{
	OSDeclareDefaultStructors(RedwoodMali);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(RedwoodMali, IOService);

bool
RedwoodMali::start(IOService * provider)
{
	if (!mtk_mali_iokit_hw_enabled() || !redwood_mali_ready()) {
		return false;
	}
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientClassKey, REDWOOD_MALI_CLIENT_CLASS);
	setProperty("GPUArchitecture", "Midgard v5");
	setName(REDWOOD_MALI_SERVICE_NAME);
	registerService();
	return true;
}

extern "C" void
RedwoodMaliStart(void)
{
	IOService * provider;
	RedwoodMali * gpu;

	/* STRICT OPT-IN GATE: zero work when meizu_mali=0 or backend not ready */
	if (!mtk_mali_iokit_hw_enabled() || !redwood_mali_ready()) {
		return;
	}
	if (gMaliServiceStarted) {
		return;
	}

	provider = IOService::getPlatform();
	if (provider == NULL) {
		IOLog("RedwoodMali: no platform expert provider\n");
		return;
	}

	if (gMaliLock == NULL) {
		gMaliLock = IOLockAlloc();
		if (gMaliLock == NULL) {
			IOLog("RedwoodMali: failed to allocate gMaliLock\n");
			return;
		}
	}

	gpu = OSTypeAlloc(RedwoodMali);
	if (gpu == NULL || !gpu->init() || !gpu->attach(provider)) {
		OSSafeReleaseNULL(gpu);
		IOLog("RedwoodMali: cannot create the service\n");
		return;
	}
	if (!gpu->start(provider)) {
		gpu->detach(provider);
		gpu->release();
		IOLog("RedwoodMali: the service did not start\n");
		return;
	}
	gMaliServiceStarted = true;
	gpu->release();
	IOLog("RedwoodMali: Midgard v5 Mali-T880 service registered (sync=%u)\n",
	      mtk_mali_iokit_sync_mode());
}

/* =========================================================================
 * RedwoodMaliUserClient IOUserClient
 * ========================================================================= */

class RedwoodMaliUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(RedwoodMaliUserClient);

	struct mali_bo_slot * fBuffers;         /* handle n is fBuffers[n - 1] */
	uint32_t              fNextBuffer;
	uint32_t              fSubmits;
	uint32_t              fFailed;
	uint32_t              fRequests;

	struct mali_bo_slot * buffer(uint32_t handle);
	void freeBuffer(struct mali_bo_slot * b);
	struct mali_bo_slot * newBuffer(IOMemoryDescriptor * backing,
	                                uint64_t from, uint64_t size,
	                                uint32_t asked, uint32_t flags,
	                                uint32_t * handle);
	IOReturn createBO(struct drm_panfrost_create_bo * request);
	IOReturn surfaceBuffer(struct redwood_surface * request);
	IOReturn submitJobs(struct drm_panfrost_submit * request);
	void flushSubmitSurfaces(uint64_t boHandlesAddr, uint32_t boCount,
	                         uint64_t recordSeq);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits * options,
	                                     IOMemoryDescriptor ** memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector,
	                                IOExternalMethodArguments * args,
	                                IOExternalMethodDispatch * dispatch,
	                                OSObject * target,
	                                void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(RedwoodMaliUserClient, IOUserClient);

bool
RedwoodMaliUserClient::start(IOService * provider)
{
	if (!mtk_mali_iokit_hw_enabled() || !redwood_mali_ready() ||
	    gMaliLock == NULL || !IOUserClient::start(provider)) {
		IOLog("RedwoodMali: a client could not be started\n");
		return false;
	}
	fBuffers = IONewZero(struct mali_bo_slot, REDWOOD_MALI_BUFFERS);
	if (fBuffers == NULL) {
		IOLog("RedwoodMali: out of memory for client BO table\n");
		return false;
	}
	mtk_mali_iokit_bo_table_init(fBuffers, REDWOOD_MALI_BUFFERS, &fNextBuffer);
	OSIncrementAtomic((SInt32 *)&gMaliClients);
	IOLog("RedwoodMali: a client opened Mali-T880 (clients=%u)\n", gMaliClients);
	return true;
}

struct mali_bo_slot *
RedwoodMaliUserClient::buffer(uint32_t handle)
{
	return mtk_mali_iokit_bo_lookup(fBuffers, REDWOOD_MALI_BUFFERS, handle);
}

/* Called with gMaliLock held. */
void
RedwoodMaliUserClient::freeBuffer(struct mali_bo_slot * b)
{
	IOMemoryDescriptor * memory;
	MiniIOSurface * surface;
	uint64_t address;
	uint64_t size;

	if (b == NULL || b->memory == NULL) {
		return;
	}
	if (b->last_seq != 0ULL) {
		(void)redwood_mali_wait(b->last_seq, 2ull * NSEC_PER_SEC);
	}
	memory  = (IOMemoryDescriptor *)b->memory;
	surface = (MiniIOSurface *)b->surface;
	address = b->address;
	size    = b->size;

	bzero(b, sizeof(*b));

	if (address != 0ULL && size != 0ULL) {
		redwood_mali_unmap(address, size);
	}
	if (memory != NULL) {
		memory->release();
	}
	if (surface != NULL) {
		MiniIOSurfaceDrop(surface);
	}
}

/*
 * Allocate a client BO handle and map every 4 KB ARM_MALI_LPAE leaf page of
 * `backing[from .. from + size)` into Mali-T880 AS0. Called with gMaliLock held.
 * Caller sets `b->memory` (and `b->surface` if IOSurface-backed) on success.
 */
struct mali_bo_slot *
RedwoodMaliUserClient::newBuffer(IOMemoryDescriptor * backing, uint64_t from,
                                 uint64_t size, uint32_t asked, uint32_t flags,
                                 uint32_t * handle)
{
	struct mali_bo_slot * b;
	uint64_t gpu_va;
	bool mapped = true;

	if (backing == NULL || size == 0ULL || size > REDWOOD_MALI_BUFFER_MAX ||
	    (size & (REDWOOD_MALI_GPU_PAGE_SIZE - 1ULL)) != 0ULL) {
		return NULL;
	}
	b = mtk_mali_iokit_bo_alloc_slot(fBuffers, REDWOOD_MALI_BUFFERS,
	                                 &fNextBuffer, handle);
	if (b == NULL) {
		IOLog("RedwoodMali: no BO handles left (%u max)\n", REDWOOD_MALI_BUFFERS);
		return NULL;
	}

	gpu_va = redwood_mali_address(size);
	if (!mtk_mali_iokit_validate_va_range(gpu_va, size)) {
		bzero(b, sizeof(*b));
		*handle = 0u;
		IOLog("RedwoodMali: invalid or exhausted GPU IOVA for %llu bytes\n",
		      (unsigned long long)size);
		return NULL;
	}
	b->address = gpu_va;

	/* Map each 4 KB Midgard LPAE page (4 per XNU 16 KB host page). */
	for (uint64_t offset = 0ULL; offset < size && mapped;
	     offset += REDWOOD_MALI_GPU_PAGE_SIZE) {
		IOByteCount length = 0;
		addr64_t phys = backing->getPhysicalSegment(from + offset, &length,
		                                            kIOMemoryMapperNone);
		mapped = (phys != 0 && redwood_mali_map(gpu_va + offset, phys));
	}

	if (!mapped) {
		redwood_mali_unmap(gpu_va, size);
		bzero(b, sizeof(*b));
		*handle = 0u;
		IOLog("RedwoodMali: failed to map %llu bytes into 4-level ARM_MALI_LPAE\n",
		      (unsigned long long)size);
		return NULL;
	}

	redwood_mali_mapped();

	{
		SInt32 idx = OSIncrementAtomic((SInt32 *)&gMaliBuffers);
		if (idx >= 0 && (uint32_t)idx < REDWOOD_MALI_MADE_SLOTS) {
			gMaliMade[idx].address = gpu_va;
			gMaliMade[idx].size    = size;
			gMaliMade[idx].asked   = asked;
			gMaliMade[idx].flags   = flags;
		}
	}

	b->size  = size;
	b->flags = flags;
	return b;
}

/* Called with gMaliLock held. */
IOReturn
RedwoodMaliUserClient::createBO(struct drm_panfrost_create_bo * request)
{
	uint64_t size;
	IOBufferMemoryDescriptor * memory;
	struct mali_bo_slot * b;

	if (request->size == 0u || (uint64_t)request->size > REDWOOD_MALI_BUFFER_MAX) {
		return kIOReturnBadArgument;
	}
	size = round_page_64((uint64_t)request->size);
	if (size == 0ULL || size > REDWOOD_MALI_BUFFER_MAX) {
		return kIOReturnBadArgument;
	}

	memory = IOBufferMemoryDescriptor::inTaskWithOptions(
		kernel_task,
		kIODirectionInOut | kIOMemoryKernelUserShared | kIOMapWriteCombineCache,
		(vm_size_t)size,
		PAGE_SIZE);
	if (memory == NULL) {
		IOLog("RedwoodMali: no memory for BO of %llu bytes\n",
		      (unsigned long long)size);
		return kIOReturnNoMemory;
	}

	b = newBuffer(memory, 0ULL, size, request->size, request->flags, &request->handle);
	if (b == NULL) {
		memory->release();
		return kIOReturnNoMemory;
	}
	b->memory = memory;
	request->offset = b->address;
	redwood_mali_tag(b->address, REDWOOD_MALI_TAG_BO, 0u, 0u, 0u, 0u, 0u);
	return kIOReturnSuccess;
}

/*
 * Import (or describe when handle == kRedwoodDescribe) a MiniIOSurface's pixel
 * backing as a Panfrost BO. Supports both normal surfaces (`s->memory` after
 * the shared state page at PAGE_SIZE) and scanout-pool surfaces (`s->scanout`
 * starting at offset 0). Called with gMaliLock held.
 */
IOReturn
RedwoodMaliUserClient::surfaceBuffer(struct redwood_surface * request)
{
	MiniIOSurface * s = MiniIOSurfaceCopy(request->surface);
	IOMemoryDescriptor * backing = NULL;
	IOMemoryDescriptor * memory = NULL;
	struct mali_bo_slot * b = NULL;
	uint64_t backingOffset = 0ULL;
	uint64_t size;

	if (s == NULL) {
		return kIOReturnNotFound;
	}
	if (s->client != NULL) {
		/* Client-owned unaligned memory is not whole-page mappable for GPU */
		MiniIOSurfaceDrop(s);
		return kIOReturnUnsupported;
	}

	size = round_page_64((uint64_t)s->info.allocSize);
	if (size == 0ULL || size > REDWOOD_MALI_BUFFER_MAX) {
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}

	if (s->scanout != NULL) {
		backing = s->scanout;
		backingOffset = 0ULL;
		memory = s->scanout;
		memory->retain();
	} else if (s->memory != NULL) {
		backing = s->memory;
		backingOffset = PAGE_SIZE;
		memory = IOSubMemoryDescriptor::withSubRange(
			s->memory, PAGE_SIZE, size, kIODirectionInOut);
	}

	if (memory == NULL || backing == NULL) {
		OSSafeReleaseNULL(memory);
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}

	request->size        = size;
	request->offset      = s->info.offset;
	request->rowBytes    = s->info.bytesPerRow;
	request->width       = s->info.width;
	request->height      = s->info.height;
	request->pixelFormat = s->info.pixelFormat;
	request->planes      = s->info.planeCount;

	if (request->handle == kRedwoodDescribe) {
		request->handle = 0u;
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	/* Deduplicate: return existing handle if this client already imported `s`. */
	b = mtk_mali_iokit_bo_find_surface(fBuffers, REDWOOD_MALI_BUFFERS, s, &request->handle);
	if (b != NULL) {
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	b = newBuffer(backing, backingOffset, size, s->info.allocSize, 0u, &request->handle);
	if (b == NULL) {
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}

	b->memory  = memory;
	b->surface = s; /* Ownership of MiniIOSurfaceCopy ref transfers to slot */

	/* Ensure CPU writes to cached IOSurface pixels reach DRAM before GPU access */
	mtk_mali_iokit_flush_surface(s->kpixels, (size_t)size);

	redwood_mali_tag(b->address, REDWOOD_MALI_TAG_IOSURFACE,
	                 s->info.width, s->info.height, s->info.bytesPerRow,
	                 s->info.pixelFormat, s->info.offset);
	return kIOReturnSuccess;
}

/* Flush cached IOSurface BOs referenced by a job chain, and optionally record
 * the job sequence number onto each BO and its MiniIOSurface::drawn field. */
void
RedwoodMaliUserClient::flushSubmitSurfaces(uint64_t boHandlesAddr,
                                           uint32_t boCount,
                                           uint64_t recordSeq)
{
	if (boHandlesAddr == 0ULL || boCount == 0u) {
		return;
	}
	if (boCount > REDWOOD_MALI_SUBMIT_MAX_BOS) {
		boCount = REDWOOD_MALI_SUBMIT_MAX_BOS;
	}

	for (uint32_t i = 0u; i < boCount; i += REDWOOD_MALI_SUBMIT_CHUNK) {
		uint32_t handles[REDWOOD_MALI_SUBMIT_CHUNK];
		uint32_t n = (boCount - i < REDWOOD_MALI_SUBMIT_CHUNK)
		             ? (boCount - i) : REDWOOD_MALI_SUBMIT_CHUNK;

		if (copyin((user_addr_t)(boHandlesAddr + (uint64_t)i * sizeof(uint32_t)),
		           handles, (size_t)n * sizeof(uint32_t)) != 0) {
			break;
		}
		for (uint32_t k = 0u; k < n; k++) {
			struct mali_bo_slot * b = buffer(handles[k]);
			if (b == NULL) {
				continue;
			}
			if (b->surface != NULL) {
				MiniIOSurface * surf = (MiniIOSurface *)b->surface;
				mtk_mali_iokit_flush_surface(surf->kpixels, (size_t)b->size);
				if (recordSeq != 0ULL) {
					os_atomic_store(&surf->drawn, (uint32_t)recordSeq, release);
				}
			}
			if (recordSeq != 0ULL) {
				b->last_seq = recordSeq;
			}
		}
	}
}

/* Called with gMaliLock held. */
IOReturn
RedwoodMaliUserClient::submitJobs(struct drm_panfrost_submit * request)
{
	uint64_t seq = 0ULL;
	uint32_t status = 0u;

	fSubmits++;
	OSIncrementAtomic((SInt32 *)&gMaliSubmits);

	if (request->jc != 0ULL) {
		/* Clean CPU D-cache for any cached IOSurface inputs before GPU reads */
		flushSubmitSurfaces(request->bo_handles, request->bo_handle_count, 0ULL);

		/* Dispatch to Midgard JS0/JS1/JS2 (synchronous when meizu_mali_sync=1) */
		seq = mtk_mali_iokit_submit(request->jc, request->requirements, &status);
		if (status != 0u) {
			fFailed++;
		}

		/* Invalidate/clean IOSurface outputs and record completed fence seq */
		if (seq != 0ULL) {
			flushSubmitSurfaces(request->bo_handles, request->bo_handle_count, seq);
		}
	}

	/* Protocol contract with redwood_drm.c: job sequence returned in `jc`. */
	request->jc = seq;
	return kIOReturnSuccess;
}

IOReturn
RedwoodMaliUserClient::clientClose(void)
{
	if (gMaliLock != NULL && fBuffers != NULL) {
		IOLockLock(gMaliLock);
		for (uint32_t i = 0u; i < REDWOOD_MALI_BUFFERS; i++) {
			if (fBuffers[i].memory != NULL) {
				freeBuffer(&fBuffers[i]);
			}
		}
		IOLockUnlock(gMaliLock);
	}
	if (fSubmits != 0u) {
		IOLog("RedwoodMali: client closed after %u job chains (%u failed)\n",
		      fSubmits, fFailed);
	}
	terminate();
	return kIOReturnSuccess;
}

void
RedwoodMaliUserClient::free(void)
{
	if (fBuffers != NULL) {
		if (gMaliLock != NULL) {
			IOLockLock(gMaliLock);
			for (uint32_t i = 0u; i < REDWOOD_MALI_BUFFERS; i++) {
				if (fBuffers[i].memory != NULL) {
					freeBuffer(&fBuffers[i]);
				}
			}
			IOLockUnlock(gMaliLock);
		}
		IODelete(fBuffers, struct mali_bo_slot, REDWOOD_MALI_BUFFERS);
		fBuffers = NULL;
	}
	IOUserClient::free();
}

IOReturn
RedwoodMaliUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options,
                                           IOMemoryDescriptor ** memory)
{
	struct mali_bo_slot * b;
	IOReturn ret = kIOReturnBadArgument;

	if (gMaliLock == NULL || fBuffers == NULL || options == NULL || memory == NULL) {
		return kIOReturnNotReady;
	}
	IOLockLock(gMaliLock);
	b = buffer((uint32_t)type);
	if (b != NULL) {
		IOMemoryDescriptor * desc = (IOMemoryDescriptor *)b->memory;
		desc->retain();
		*memory  = desc;
		*options = 0;
		ret = kIOReturnSuccess;
	}
	IOLockUnlock(gMaliLock);
	return ret;
}

IOReturn
RedwoodMaliUserClient::externalMethod(uint32_t selector,
                                      IOExternalMethodArguments * args,
                                      IOExternalMethodDispatch * dispatch,
                                      OSObject * target,
                                      void * reference)
{
	union {
		struct drm_gem_close              close;
		struct drm_panfrost_submit        submit;
		struct drm_panfrost_wait_bo       wait;
		struct drm_panfrost_create_bo     create;
		struct drm_panfrost_mmap_bo       mmap;
		struct drm_panfrost_get_param     param;
		struct drm_panfrost_get_bo_offset offset;
		struct drm_panfrost_madvise       madvise;
		struct redwood_show               show;
		struct redwood_surface            surface;
		struct redwood_wait               waitseq;
		struct redwood_surface_seq        sseq;
	} r;
	size_t size;
	size_t minSize;
	struct mali_bo_slot * b;
	IOReturn ret = kIOReturnSuccess;

	(void)dispatch;
	(void)target;
	(void)reference;

	if (args == NULL || args->structureInput == NULL || fBuffers == NULL ||
	    gMaliLock == NULL) {
		return kIOReturnBadArgument;
	}
	if (!mtk_mali_iokit_hw_enabled() || !redwood_mali_ready()) {
		return kIOReturnNotReady;
	}

	size = args->structureInputSize;
	if (size > sizeof(r)) {
		return kIOReturnBadArgument;
	}
	minSize = mtk_mali_iokit_min_input_size(selector);
	if (minSize == 0u) {
		if (selector != kPanfrostPerfcntEnable && selector != kPanfrostPerfcntDump) {
			IOLog("RedwoodMali: unsupported selector %#x (%zu bytes)\n",
			      selector, size);
		}
		return kIOReturnUnsupported;
	}
	if (size < minSize) {
		return kIOReturnBadArgument;
	}

	bzero(&r, sizeof(r));
	memcpy(&r, args->structureInput, size);

	/* Lock-free wait paths (kRedwoodWait 0x7d & kPanfrostWaitBO 0x41) */
	if (selector == kRedwoodWait || selector == kPanfrostWaitBO) {
		uint64_t seq = r.waitseq.seq;
		int64_t timeout = r.waitseq.timeout_ns;

		if (selector == kPanfrostWaitBO) {
			IOLockLock(gMaliLock);
			b = buffer(r.wait.handle);
			seq = (b != NULL) ? b->last_seq : 0ULL;
			IOLockUnlock(gMaliLock);
			timeout = r.wait.timeout_ns;
			if (b == NULL) {
				return kIOReturnNotFound;
			}
		}

		ret = (seq == 0ULL ||
		       redwood_mali_wait(seq, timeout > 0 ? (uint64_t)timeout : 0ULL))
		      ? kIOReturnSuccess : kIOReturnTimeout;

		if (args->structureOutput != NULL && args->structureOutputSize >= size) {
			memcpy(args->structureOutput, &r, size);
			args->structureOutputSize = (uint32_t)size;
		}
		return ret;
	}

	IOLockLock(gMaliLock);
	if (fRequests < 32u) {
		fRequests++;
		IOLog("RedwoodMali: selector %#x (%zu bytes)\n", selector, size);
	}

	switch (selector) {
	case kPanfrostGetParam:
		if (!redwood_mali_parameter(r.param.param, &r.param.value)) {
			ret = kIOReturnBadArgument;
		}
		break;

	case kPanfrostCreateBO:
		ret = createBO(&r.create);
		break;

	case kPanfrostMmapBO:
		if (r.mmap.flags != 0u) {
			ret = kIOReturnBadArgument;
		} else if (buffer(r.mmap.handle) == NULL) {
			ret = kIOReturnNotFound;
		} else {
			r.mmap.offset = (uint64_t)r.mmap.handle << 12;
		}
		break;

	case kPanfrostGetBOOffset:
		b = buffer(r.offset.handle);
		if (b != NULL) {
			r.offset.offset = b->address;
		} else {
			r.offset.offset = 0ULL;
			ret = kIOReturnNotFound;
		}
		break;

	case kPanfrostSubmit:
		ret = submitJobs(&r.submit);
		break;

	case kPanfrostMadvise:
		b = buffer(r.madvise.handle);
		if (b != NULL) {
			r.madvise.retained = 1u;
		} else {
			r.madvise.retained = 0u;
			ret = kIOReturnNotFound;
		}
		break;

	case kDrmGemClose:
		b = buffer(r.close.handle);
		if (b != NULL) {
			if (mtk_mali_iokit_bo_release_slot(b)) {
				freeBuffer(b);
			}
		} else {
			ret = kIOReturnNotFound;
		}
		break;

	case kRedwoodSurface:
		ret = surfaceBuffer(&r.surface);
		break;

	case kRedwoodSurfaceSeq: {
		MiniIOSurface * surface = MiniIOSurfaceCopy(r.sseq.surface);
		if (surface != NULL) {
			static uint32_t overDisplayed;
			uint32_t drawnSeq;

			if (r.sseq.seq == REDWOOD_SEQ_PENDING && surface->useCount[0] != 0u) {
				overDisplayed++;
				if (overDisplayed <= 8u || (overDisplayed & 255u) == 0u) {
					IOLog("RedwoodMali: surface %u drawn while displayed (%u total)\n",
					      r.sseq.surface, overDisplayed);
				}
			}
			drawnSeq = (r.sseq.seq == REDWOOD_SEQ_PENDING)
			           ? 0xFFFFFFFFu : (uint32_t)r.sseq.seq;
			os_atomic_store(&surface->drawn, drawnSeq, release);
			MiniIOSurfaceDrop(surface);
		} else {
			ret = kIOReturnNotFound;
		}
		break;
	}

	case kRedwoodShow: {
		uint64_t bytes = 0ULL;
		uint8_t * pixels = NULL;

		if (!mtk_mali_iokit_validate_show_req(&r.show, &bytes)) {
			ret = kIOReturnBadArgument;
			break;
		}
		pixels = (uint8_t *)IOMallocData((size_t)bytes);
		if (pixels == NULL) {
			ret = kIOReturnNoMemory;
			break;
		}
		if (copyin((user_addr_t)r.show.pixels, pixels, (size_t)bytes) != 0) {
			ret = kIOReturnVMError;
		} else {
			MiniIOMobileFramebufferShow(pixels, r.show.width, r.show.height,
			                            r.show.rowBytes);
			OSIncrementAtomic((SInt32 *)&gMaliShown);
		}
		IOFreeData(pixels, (size_t)bytes);
		break;
	}

	default:
		ret = kIOReturnUnsupported;
		break;
	}

	IOLockUnlock(gMaliLock);

	if (args->structureOutput != NULL && args->structureOutputSize >= size) {
		memcpy(args->structureOutput, &r, size);
		args->structureOutputSize = (uint32_t)size;
	}
	return ret;
}
