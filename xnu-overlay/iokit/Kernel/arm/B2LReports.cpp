/*
 * S10 port, round 151: IOReportHub, the service through which libIOReport reads what the drivers report.
 *
 * After HakiOS (oosexgang/hakios-xnu-kernel at af2c289, drivers/iokit/MiniIOReport.cpp), Apple Public Source License 2.0
 * (the text: userspace/hakios-audio/LICENSE.APSL-2.0.txt). Its account of the user client, of libIOReport 116 and Darwin 27:
 *
 *   0  open, 1 close              nothing in or out
 *   2  configure interests        in: { uint32 count; uint32 pad; { uint64 driver, channel, channel type }[count] }, the driver
 *                                 by its registry entry; out: the subscription's number, which is also the memory type of its
 *                                 buffer. Each driver says how many elements it needs and begins to count.
 *   3  update                     in: the subscription. Each driver writes its channels' elements into the buffer.
 *   5  update with deltas         in: the subscription and a snapshot's tag. The same, with the simple channels as what they
 *                                 grew by since the last update with that tag.
 *
 * A driver says what it reports in its IOReportLegend property; libIOReport finds that in the registry without help, and needs
 * this service for the values. Without it every subscription failed here: "Could not open IOReportHub".
 *
 * Changed here: the sizes are asked of what the caller really sent (a count is bounded before it is multiplied), a
 * subscription that got no driver at all is freed whole, and it can be left out with b2l_ioreport=0.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKernelReportStructs.h>
#include <IOKit/IOReportTypes.h>
#include <pexpert/pexpert.h>
#include <arm64/b2l_diag.h>

extern "C" void b2l_reports_start(void);

enum { kHubOpen, kHubClose, kHubConfigure, kHubUpdate, kHubUpdateDeltas = 5 };

#define HUB_SUBSCRIPTIONS       16              /* a client's at once */
#define HUB_SNAPSHOTS           8               /* a subscription's tags at once */
#define HUB_INTERESTS           (16 * 1024)     /* channels in one subscription */
#define HUB_ELEMENTS            (64 * 1024)     /* elements in one buffer: 4 MB */

struct hubInterest {
	uint64_t driver, channel, type;
};

/* the channels of one driver, in the order they were asked for */
struct hubDriver {
	IOService *service;
	IOReportChannelList *list;
	size_t listSize;
};

struct hubSnapshot {
	uint64_t tag;
	IOReportElement *last;
	uint32_t count;
};

struct hubSubscription {
	hubDriver *drivers;
	uint32_t driverCount, elements, nextSnapshot;
	IOBufferMemoryDescriptor *shared, *staging;     /* the client's mapping; where the drivers append */
	hubSnapshot snapshots[HUB_SNAPSHOTS];
};

class IOReportHub : public IOService {
	OSDeclareDefaultStructors(IOReportHub);
};
OSDefineMetaClassAndStructors(IOReportHub, IOService);

class IOReportUserClient : public IOUserClient {
	OSDeclareDefaultStructors(IOReportUserClient);
	IOLock *fLock;
	hubSubscription *fSubscriptions[HUB_SUBSCRIPTIONS];
	IOReturn configure(const uint8_t *bytes, size_t size, uint64_t *token);
	IOReturn update(uint64_t token, uint64_t tag);
	void deltas(hubSubscription *s, uint64_t tag, uint32_t got);
	static void drop(hubSubscription *s);
	void dropAll();
	hubSubscription *find(uint64_t token) { return token >= 1 && token <= HUB_SUBSCRIPTIONS ? fSubscriptions[token - 1] : NULL; }
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
	IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(IOReportUserClient, IOUserClient);

bool
IOReportUserClient::start(IOService *provider)
{
	if (!IOUserClient::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse);
	fLock = IOLockAlloc();
	return fLock != NULL;
}

void
IOReportUserClient::free(void)
{
	if (fLock != NULL) {
		dropAll();
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOUserClient::free();
}

IOReturn
IOReportUserClient::clientClose(void)
{
	IOLockLock(fLock);
	dropAll();
	IOLockUnlock(fLock);
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
IOReportUserClient::dropAll()
{
	for (unsigned i = 0; i < HUB_SUBSCRIPTIONS; i++) {
		if (fSubscriptions[i] != NULL) {
			drop(fSubscriptions[i]);
			fSubscriptions[i] = NULL;
		}
	}
}

/* the drivers stop counting what nobody reads any more */
void
IOReportUserClient::drop(hubSubscription *s)
{
	for (uint32_t i = 0; s->drivers != NULL && i < s->driverCount; i++) {
		hubDriver *const d = &s->drivers[i];
		if (d->service != NULL) {
			int channels = 0;
			(void)d->service->configureReport(d->list, kIOReportDisable, &channels, NULL);
			d->service->release();
		}
		if (d->list != NULL) {
			IOFreeData(d->list, d->listSize);
		}
	}
	if (s->drivers != NULL) {
		IODelete(s->drivers, hubDriver, s->driverCount);
	}
	for (unsigned i = 0; i < HUB_SNAPSHOTS; i++) {
		if (s->snapshots[i].last != NULL) {
			IOFreeData(s->snapshots[i].last, sizeof(IOReportElement) * s->snapshots[i].count);
		}
	}
	OSSafeReleaseNULL(s->shared);
	OSSafeReleaseNULL(s->staging);
	IOFreeType(s, hubSubscription);
}

IOReturn
IOReportUserClient::configure(const uint8_t *bytes, size_t size, uint64_t *token)
{
	uint32_t count = 0, slot = 0, drivers = 0, total = 0;

	if (size < 8) {
		return kIOReturnBadArgument;
	}
	memcpy(&count, bytes, sizeof(count));
	if (count == 0 || count > HUB_INTERESTS || size < 8 + (size_t)count * sizeof(hubInterest)) {
		return kIOReturnBadArgument;
	}
	while (slot < HUB_SUBSCRIPTIONS && fSubscriptions[slot] != NULL) {
		slot++;
	}
	if (slot == HUB_SUBSCRIPTIONS) {
		return kIOReturnNoResources;
	}
	hubInterest *const wanted = (hubInterest *)IOMallocZeroData(sizeof(hubInterest) * count);
	uint64_t *const ids = (uint64_t *)IOMallocZeroData(sizeof(uint64_t) * count);
	uint32_t *const channels = (uint32_t *)IOMallocZeroData(sizeof(uint32_t) * count);
	hubSubscription *s = wanted != NULL && ids != NULL && channels != NULL ? IOMallocType(hubSubscription) : NULL;
	IOReturn result = s != NULL ? kIOReturnSuccess : kIOReturnNoMemory;

	if (s != NULL) {
		memcpy(wanted, bytes + 8, sizeof(hubInterest) * count);
		for (uint32_t i = 0; i < count; i++) {          /* the drivers, each once */
			uint32_t d = 0;
			while (d < drivers && ids[d] != wanted[i].driver) {
				d++;
			}
			if (d == drivers) {
				ids[drivers++] = wanted[i].driver;
			}
			channels[d]++;
		}
		s->drivers = IONewZero(hubDriver, drivers);
		s->driverCount = s->drivers != NULL ? drivers : 0;
	}
	for (uint32_t d = 0; s != NULL && d < s->driverCount; d++) {
		hubDriver *const driver = &s->drivers[d];
		int elements = 0, enabled = 0;

		driver->listSize = sizeof(IOReportChannelList) + sizeof(IOReportChannel) * channels[d];
		driver->list = (IOReportChannelList *)IOMallocZeroData(driver->listSize);
		if (driver->list == NULL) {
			continue;
		}
		for (uint32_t i = 0; i < count; i++) {
			if (wanted[i].driver == ids[d]) {
				IOReportChannel *const c = &driver->list->channels[driver->list->nchannels++];
				c->channel_id = wanted[i].channel;
				memcpy(&c->channel_type, &wanted[i].type, sizeof(c->channel_type));
			}
		}
		OSDictionary *matching = IOService::registryEntryIDMatching(ids[d]);
		IOService *service = matching != NULL ? IOService::copyMatchingService(matching) : NULL;
		OSSafeReleaseNULL(matching);
		if (service == NULL) {
			continue;               /* gone since its legend was read: its channels are not in the buffer */
		}
		const IOReturn ret = service->configureReport(driver->list, kIOReportGetDimensions, &elements, NULL);
		if (ret != kIOReturnSuccess || elements < 0 || elements > HUB_ELEMENTS || total + (uint32_t)elements > HUB_ELEMENTS) {
			static unsigned said;
			if (said++ < 8) {
				b2l_diag_record("B2L REPORTS: %s gives %d elements for %u channels (0x%x): left out\n", service->getName(),
				    elements, driver->list->nchannels, ret);
			}
			service->release();
			continue;
		}
		(void)service->configureReport(driver->list, kIOReportEnable, &enabled, NULL);
		driver->service = service;
		total += (uint32_t)elements;
	}
	if (s != NULL && total != 0) {
		s->elements = total;
		s->shared = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut | kIOMemoryKernelUserShared,
		    sizeof(IOReportElement) * total, page_size);
		s->staging = IOBufferMemoryDescriptor::withCapacity(sizeof(IOReportElement) * total, kIODirectionInOut);
		result = s->shared != NULL && s->staging != NULL ? kIOReturnSuccess : kIOReturnNoMemory;
	} else if (s != NULL) {
		result = kIOReturnBadArgument;          /* Apple's word for channels without a single element */
	}
	if (wanted != NULL) {
		IOFreeData(wanted, sizeof(hubInterest) * count);
	}
	if (ids != NULL) {
		IOFreeData(ids, sizeof(uint64_t) * count);
	}
	if (channels != NULL) {
		IOFreeData(channels, sizeof(uint32_t) * count);
	}
	if (result == kIOReturnSuccess) {
		bzero(s->shared->getBytesNoCopy(), sizeof(IOReportElement) * total);
		fSubscriptions[slot] = s;
		*token = slot + 1;
	} else if (s != NULL) {
		drop(s);
	}
	return result;
}

IOReturn
IOReportUserClient::update(uint64_t token, uint64_t tag)
{
	hubSubscription *const s = find(token);

	if (s == NULL) {
		return kIOReturnBadArgument;
	}
	s->staging->setLength(0);
	for (uint32_t d = 0; d < s->driverCount; d++) {
		int added = 0;
		if (s->drivers[d].service != NULL) {
			(void)s->drivers[d].service->updateReport(s->drivers[d].list, kIOReportCopyChannelData, &added, s->staging);
		}
	}
	IOReportElement *const out = (IOReportElement *)s->shared->getBytesNoCopy();
	uint32_t got = (uint32_t)(s->staging->getLength() / sizeof(IOReportElement));
	got = got > s->elements ? s->elements : got;
	memcpy(out, s->staging->getBytesNoCopy(), sizeof(IOReportElement) * got);
	bzero(out + got, sizeof(IOReportElement) * (s->elements - got));        /* no channel's: libIOReport steps over them */
	if (tag != 0) {
		deltas(s, tag, got);
	}
	return kIOReturnSuccess;
}

void
IOReportUserClient::deltas(hubSubscription *s, uint64_t tag, uint32_t got)
{
	IOReportElement *const out = (IOReportElement *)s->shared->getBytesNoCopy();
	const IOReportElement *const in = (const IOReportElement *)s->staging->getBytesNoCopy();
	hubSnapshot *snapshot = NULL;

	for (unsigned i = 0; i < HUB_SNAPSHOTS; i++) {
		if (s->snapshots[i].last != NULL && s->snapshots[i].tag == tag) {
			snapshot = &s->snapshots[i];
		}
	}
	if (snapshot == NULL) {
		snapshot = &s->snapshots[s->nextSnapshot++ % HUB_SNAPSHOTS];
		if (snapshot->last != NULL) {
			IOFreeData(snapshot->last, sizeof(IOReportElement) * snapshot->count);
		}
		snapshot->last = NULL;
		snapshot->count = 0;
		snapshot->tag = tag;
	}
	for (uint32_t i = 0; i < got; i++) {
		const IOReportElement *before = NULL;
		const int format = in[i].channel_type.report_format;
		const int values = format == kIOReportFormatSimple ? 1 : format == kIOReportFormatSimpleArray ? IOR_VALUES_PER_ELEMENT : 0;

		/* the same element at the last update: nearly always at the same place */
		for (uint32_t j = 0; values != 0 && j < snapshot->count && before == NULL; j++) {
			const IOReportElement *const e = &snapshot->last[(i + j) % snapshot->count];
			if (e->provider_id == in[i].provider_id && e->channel_id == in[i].channel_id &&
			    e->channel_type.element_idx == in[i].channel_type.element_idx) {
				before = e;
			}
		}
		for (int v = 0; before != NULL && v < values; v++) {
			const int64_t now = in[i].values.v[v], then = before->values.v[v];
			out[i].values.v[v] = now >= then ? now - then : now;
		}
	}
	if (snapshot->count != got) {
		if (snapshot->last != NULL) {
			IOFreeData(snapshot->last, sizeof(IOReportElement) * snapshot->count);
		}
		snapshot->last = got != 0 ? (IOReportElement *)IOMallocData(sizeof(IOReportElement) * got) : NULL;
		snapshot->count = snapshot->last != NULL ? got : 0;
	}
	if (snapshot->last != NULL) {
		memcpy(snapshot->last, in, sizeof(IOReportElement) * got);
	}
}

IOReturn
IOReportUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch __unused,
    OSObject *target __unused, void *reference __unused)
{
	IOReturn result = kIOReturnUnsupported;

	switch (selector) {
	case kHubOpen:
	case kHubClose:
		return kIOReturnSuccess;

	case kHubConfigure: {
		const uint8_t *bytes = (const uint8_t *)args->structureInput;
		size_t size = args->structureInputSize;
		uint8_t *copied = NULL;
		uint64_t token = 0;

		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		if (bytes == NULL && args->structureInputDescriptor != NULL) {          /* past 4 KB it comes as a descriptor */
			size = (size_t)args->structureInputDescriptor->getLength();
			if (size < 8 || size > 8 + sizeof(hubInterest) * HUB_INTERESTS) {
				return kIOReturnBadArgument;
			}
			copied = (uint8_t *)IOMallocData(size);
			if (copied == NULL) {
				return kIOReturnNoMemory;
			}
			result = args->structureInputDescriptor->prepare(kIODirectionOut);
			if (result == kIOReturnSuccess) {
				const bool whole = args->structureInputDescriptor->readBytes(0, copied, size) == size;
				(void)args->structureInputDescriptor->complete(kIODirectionOut);
				bytes = whole ? copied : NULL;
			}
		}
		if (bytes != NULL) {
			IOLockLock(fLock);
			result = configure(bytes, size, &token);
			IOLockUnlock(fLock);
		} else {
			result = kIOReturnBadArgument;
		}
		if (copied != NULL) {
			IOFreeData(copied, size);
		}
		args->scalarOutput[0] = token;
		args->scalarOutputCount = 1;
		return result;
	}

	case kHubUpdate:
	case kHubUpdateDeltas:
		if (args->scalarInputCount < (selector == kHubUpdate ? 1u : 2u)) {
			return kIOReturnBadArgument;
		}
		IOLockLock(fLock);
		result = update(args->scalarInput[0], selector == kHubUpdate ? 0 : args->scalarInput[1]);
		IOLockUnlock(fLock);
		return result;
	}
	return result;
}

IOReturn
IOReportUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	IOReturn result = kIOReturnBadArgument;

	IOLockLock(fLock);
	hubSubscription *const s = find(type);
	if (s != NULL) {
		s->shared->retain();
		*memory = s->shared;
		*options = kIOMapReadOnly;
		result = kIOReturnSuccess;
	}
	IOLockUnlock(fLock);
	return result;
}

/* Where the real one is: IOService:/IOResources/IOReportHub. */
void
b2l_reports_start(void)
{
	int wanted = 1;
	IOService *const resources = IOService::getResourceService();

	PE_parse_boot_argn("b2l_ioreport", &wanted, sizeof(wanted));
	if (!wanted) {
		b2l_diag_record("B2L REPORTS: no IOReportHub (b2l_ioreport=0)\n");
		return;
	}
	IOReportHub *hub = OSTypeAlloc(IOReportHub);
	if (hub == NULL || !hub->init() || !hub->attach(resources)) {
		OSSafeReleaseNULL(hub);
		return;
	}
	if (!hub->start(resources)) {
		hub->detach(resources);
	} else {
		hub->setProperty(kIOUserClientClassKey, "IOReportUserClient");
		hub->setName("IOReportHub");
		hub->registerService();
		b2l_diag_record("B2L REPORTS: IOReportHub is there\n");
	}
	hub->release();
}
