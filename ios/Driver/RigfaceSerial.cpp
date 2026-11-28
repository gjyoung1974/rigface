#include <os/log.h>

#include <DriverKit/DriverKit.h>
#include <DriverKit/IOLib.h>
#include <DriverKit/OSData.h>
#include <USBDriverKit/USBDriverKit.h>

#include "RigfaceSerial.h"
#include "RigfaceSerialClient.h"
#include "RigfaceSerialShared.h"

#define LOG(fmt, ...) os_log(OS_LOG_DEFAULT, "RigfaceSerial: " fmt, ##__VA_ARGS__)

namespace {

constexpr uint32_t IO_SIZE = 1024;         // one transfer, either way
constexpr uint32_t RING = 8192;            // received and not yet taken: seconds of CAT

}  // namespace

struct RigfaceSerial_IVars {
    IOUSBHostInterface *interface = nullptr;
    IOUSBHostPipe *in = nullptr, *out = nullptr;
    IOBufferMemoryDescriptor *inBuf = nullptr, *outBuf = nullptr;
    uint8_t *inData = nullptr, *outData = nullptr;
    OSAction *readAction = nullptr;
    bool stopping = false;

    IOLock *lock = nullptr;                // everything below
    uint8_t ring[RING];
    uint32_t head = 0, count = 0;
    OSAction *waiter = nullptr;
    IOUserClient *client = nullptr;
};

bool RigfaceSerial::init()
{
    if (!super::init())
        return false;
    ivars = IONewZero(RigfaceSerial_IVars, 1);
    if (!ivars)
        return false;
    ivars->lock = IOLockAlloc();
    return ivars->lock != nullptr;
}

void RigfaceSerial::free()
{
    if (ivars) {
        OSSafeReleaseNULL(ivars->waiter);
        OSSafeReleaseNULL(ivars->readAction);
        OSSafeReleaseNULL(ivars->inBuf);
        OSSafeReleaseNULL(ivars->outBuf);
        OSSafeReleaseNULL(ivars->in);
        OSSafeReleaseNULL(ivars->out);
        OSSafeReleaseNULL(ivars->interface);
        if (ivars->lock)
            IOLockFree(ivars->lock);
        IODelete(ivars, RigfaceSerial_IVars, 1);
    }
    super::free();
}

/// A buffer for one transfer, and where its bytes are in this process.
static kern_return_t transfer_buffer(IOUSBHostInterface *interface, IOOptionBits direction,
                                     IOBufferMemoryDescriptor **buffer, uint8_t **data)
{
    kern_return_t ret = interface->CreateIOBuffer(direction, IO_SIZE, buffer);
    if (ret != kIOReturnSuccess)
        return ret;
    IOAddressSegment range = {};
    ret = (*buffer)->GetAddressRange(&range);
    if (ret == kIOReturnSuccess)
        *data = reinterpret_cast<uint8_t *>(range.address);
    return ret;
}

kern_return_t RigfaceSerial::Start_Impl(IOService *provider)
{
    kern_return_t ret = Start(provider, SUPERDISPATCH);
    if (ret != kIOReturnSuccess)
        return ret;
    ivars->interface = OSDynamicCast(IOUSBHostInterface, provider);
    if (!ivars->interface) {
        Stop(provider, SUPERDISPATCH);
        return kIOReturnNoDevice;
    }
    ivars->interface->retain();
    ret = ivars->interface->Open(this, 0, nullptr);
    if (ret != kIOReturnSuccess) {
        LOG("cannot open the interface: 0x%x", ret);
        Stop(provider, SUPERDISPATCH);
        return ret;
    }

    // the data interface's two bulk endpoints
    uint8_t inAddress = 0, outAddress = 0;
    if (const IOUSBConfigurationDescriptor *config = ivars->interface->CopyConfigurationDescriptor()) {
        const IOUSBInterfaceDescriptor *desc = ivars->interface->GetInterfaceDescriptor(config);
        const IOUSBEndpointDescriptor *ep = nullptr;
        while (desc && (ep = IOUSBGetNextEndpointDescriptor(
                            config, desc, reinterpret_cast<const IOUSBDescriptorHeader *>(ep)))) {
            if (IOUSBGetEndpointType(ep) != kIOUSBEndpointTypeBulk)
                continue;
            if (IOUSBGetEndpointDirection(ep) == kIOUSBEndpointDirectionIn)
                inAddress = ep->bEndpointAddress;
            else
                outAddress = ep->bEndpointAddress;
        }
        IOUSBHostFreeDescriptor(config);
    }
    if (!inAddress || !outAddress) {
        LOG("no bulk pipes on this interface");
        ret = kIOReturnNotFound;
    }
    if (ret == kIOReturnSuccess)
        ret = ivars->interface->CopyPipe(inAddress, &ivars->in);
    if (ret == kIOReturnSuccess)
        ret = ivars->interface->CopyPipe(outAddress, &ivars->out);
    if (ret == kIOReturnSuccess)
        ret = transfer_buffer(ivars->interface, kIOMemoryDirectionIn, &ivars->inBuf, &ivars->inData);
    if (ret == kIOReturnSuccess)
        ret = transfer_buffer(ivars->interface, kIOMemoryDirectionOut, &ivars->outBuf, &ivars->outData);
    if (ret == kIOReturnSuccess)
        ret = CreateActionReadComplete(0, &ivars->readAction);
    if (ret == kIOReturnSuccess)
        ret = ivars->in->AsyncIO(ivars->inBuf, IO_SIZE, ivars->readAction, 0);
    if (ret != kIOReturnSuccess) {
        LOG("cannot start: 0x%x", ret);
        ivars->interface->Close(this, 0);
        Stop(provider, SUPERDISPATCH);
        return ret;
    }
    LOG("started, pipes 0x%02x in, 0x%02x out", inAddress, outAddress);
    return RegisterService();
}

kern_return_t RigfaceSerial::Stop_Impl(IOService *provider)
{
    ivars->stopping = true;
    if (ivars->in)
        ivars->in->Abort(kIOUSBAbortSynchronous, kIOReturnAborted, this);
    if (ivars->out)
        ivars->out->Abort(kIOUSBAbortSynchronous, kIOReturnAborted, this);
    if (ivars->interface)
        ivars->interface->Close(this, 0);
    return Stop(provider, SUPERDISPATCH);
}

kern_return_t RigfaceSerial::NewUserClient_Impl(uint32_t, IOUserClient **userClient)
{
    IOService *client = nullptr;
    kern_return_t ret = Create(this, "UserClientProperties", &client);
    if (ret != kIOReturnSuccess)
        return ret;
    *userClient = OSDynamicCast(IOUserClient, client);
    if (!*userClient) {
        client->release();
        return kIOReturnError;
    }
    return kIOReturnSuccess;
}

void RigfaceSerial::ReadComplete_Impl(OSAction *, IOReturn status, uint32_t actualByteCount, uint64_t)
{
    OSAction *waiter = nullptr;
    IOUserClient *client = nullptr;
    if (status == kIOReturnSuccess && actualByteCount) {
        IOLockLock(ivars->lock);
        // more than the app has taken in seconds: the newest bytes are dropped
        const uint32_t n = actualByteCount < RING - ivars->count ? actualByteCount : RING - ivars->count;
        for (uint32_t i = 0; i < n; ++i)
            ivars->ring[(ivars->head + ivars->count + i) % RING] = ivars->inData[i];
        ivars->count += n;
        waiter = ivars->waiter;
        ivars->waiter = nullptr;
        client = ivars->client;
        if (client)
            client->retain();
        IOLockUnlock(ivars->lock);
    }
    if (waiter && client)
        client->AsyncCompletion(waiter, kIOReturnSuccess, nullptr, 0);
    OSSafeReleaseNULL(waiter);
    OSSafeReleaseNULL(client);

    if (ivars->stopping || status == kIOReturnAborted || status == kIOReturnNotAttached
        || status == kIOReturnNoDevice)
        return;
    if (status != kIOReturnSuccess) {
        LOG("read: 0x%x", status);
        ivars->in->ClearStall(true);
    }
    const kern_return_t ret = ivars->in->AsyncIO(ivars->inBuf, IO_SIZE, ivars->readAction, 0);
    if (ret != kIOReturnSuccess)
        LOG("cannot read on: 0x%x", ret);
}

kern_return_t RigfaceSerial::Send(const void *data, uint32_t length)
{
    if (!ivars->out || !ivars->outData || ivars->stopping)
        return kIOReturnNotReady;
    if (length > IO_SIZE)
        return kIOReturnBadArgument;
    if (!length)
        return kIOReturnSuccess;
    memcpy(ivars->outData, data, length);
    uint32_t sent = 0;
    return ivars->out->IO(ivars->outBuf, length, &sent, 1000);
}

uint32_t RigfaceSerial::Take(void *data, uint32_t capacity)
{
    uint8_t *to = static_cast<uint8_t *>(data);
    IOLockLock(ivars->lock);
    const uint32_t n = capacity < ivars->count ? capacity : ivars->count;
    for (uint32_t i = 0; i < n; ++i)
        to[i] = ivars->ring[(ivars->head + i) % RING];
    ivars->head = (ivars->head + n) % RING;
    ivars->count -= n;
    IOLockUnlock(ivars->lock);
    return n;
}

void RigfaceSerial::SetClient(IOUserClient *client)
{
    IOLockLock(ivars->lock);
    ivars->client = client;                // not retained: it tells us when it goes
    OSAction *waiter = ivars->waiter;
    ivars->waiter = nullptr;
    if (client)                            // a new app: nothing stale for it
        ivars->head = ivars->count = 0;
    IOLockUnlock(ivars->lock);
    OSSafeReleaseNULL(waiter);
}

void RigfaceSerial::Wait(OSAction *completion)
{
    completion->retain();
    IOLockLock(ivars->lock);
    OSAction *old = ivars->waiter;
    IOUserClient *client = ivars->client;
    const bool ready = ivars->count > 0;
    ivars->waiter = ready ? nullptr : completion;
    if (client)
        client->retain();
    IOLockUnlock(ivars->lock);
    OSSafeReleaseNULL(old);
    if (ready) {
        if (client)
            client->AsyncCompletion(completion, kIOReturnSuccess, nullptr, 0);
        completion->release();
    }
    OSSafeReleaseNULL(client);
}

// ---- the app's connection --------------------------------------------------------------

struct RigfaceSerialClient_IVars {
    RigfaceSerial *driver = nullptr;
};

bool RigfaceSerialClient::init()
{
    if (!super::init())
        return false;
    ivars = IONewZero(RigfaceSerialClient_IVars, 1);
    return ivars != nullptr;
}

void RigfaceSerialClient::free()
{
    if (ivars) {
        OSSafeReleaseNULL(ivars->driver);
        IODelete(ivars, RigfaceSerialClient_IVars, 1);
    }
    super::free();
}

kern_return_t RigfaceSerialClient::Start_Impl(IOService *provider)
{
    kern_return_t ret = Start(provider, SUPERDISPATCH);
    if (ret != kIOReturnSuccess)
        return ret;
    ivars->driver = OSDynamicCast(RigfaceSerial, provider);
    if (!ivars->driver) {
        Stop(provider, SUPERDISPATCH);
        return kIOReturnNoDevice;
    }
    ivars->driver->retain();
    ivars->driver->SetClient(this);
    return kIOReturnSuccess;
}

kern_return_t RigfaceSerialClient::Stop_Impl(IOService *provider)
{
    if (ivars->driver)
        ivars->driver->SetClient(nullptr);
    return Stop(provider, SUPERDISPATCH);
}

kern_return_t RigfaceSerialClient::ExternalMethod(uint64_t selector, IOUserClientMethodArguments *arguments,
                                                  const IOUserClientMethodDispatch *, OSObject *, void *)
{
    if (!ivars->driver || !arguments)
        return kIOReturnNotReady;
    switch (selector) {
    case kRigfaceSerialWrite:
        if (!arguments->structureInput)
            return kIOReturnBadArgument;
        return ivars->driver->Send(arguments->structureInput->getBytesNoCopy(),
                                   uint32_t(arguments->structureInput->getLength()));
    case kRigfaceSerialRead: {
        if (arguments->structureOutputMaximumSize < sizeof(RigfaceSerialData))
            return kIOReturnBadArgument;
        RigfaceSerialData reply = {};
        reply.length = uint16_t(ivars->driver->Take(reply.bytes, sizeof reply.bytes));
        arguments->structureOutput = OSData::withBytes(&reply, sizeof reply);
        return arguments->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    case kRigfaceSerialWait:
        if (!arguments->completion)
            return kIOReturnBadArgument;
        ivars->driver->Wait(arguments->completion);
        return kIOReturnSuccess;
    default:
        return kIOReturnUnsupported;
    }
}
