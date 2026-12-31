// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only AppleSMC service for stock monitors (Mac Performance Monitor,
// Stats). The tablet has no SMC hardware: this publishes the AppleSMC IOService
// and its selector-2 user client, and answers a whitelist of temperature keys
// from the live Sm8750Thermal / AppleSmartBattery registry properties. Charge
// keys such as CHLS and every write are unsupported, so powerd keeps the same
// no-charge-limit behavior it has without an AppleSMC node.
#include "SmcTempProtocol.h"
#include "BaldurThermalBoard.h"

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSObject.h>
#include <pexpert/pexpert.h>
#include <kern/task.h>

namespace {

IOService *copyMatchingServiceClass(const char *className) {
    OSDictionary *matching = IOService::serviceMatching(className);
    IOService *service = matching ? IOService::copyMatchingService(matching) : nullptr;
    OSSafeReleaseNULL(matching);
    return service;
}

int64_t numberProperty(IOService *service, const char *key, bool *present) {
    OSObject *object = service ? service->copyProperty(key) : nullptr;
    OSNumber *number = OSDynamicCast(OSNumber, object);
    const bool found = number != nullptr;
    int64_t value = 0;
    // Sm8750Thermal and AppleSmartBattery publish signed readings as 32-bit OSNumbers.
    if (number) value = int32_t(number->unsigned32BitValue());
    if (present) *present = found;
    OSSafeReleaseNULL(object);
    return value;
}

baldursmc::SmcTempSnapshot sampleSnapshot() {
    baldursmc::SmcTempSnapshot sample;

    if (IOService *thermal = copyMatchingServiceClass("Sm8750Thermal")) {
        bool present = false;
        const int64_t validSensors = numberProperty(thermal, "tsens-valid-sensors", &present);
        sample.thermalReady = present &&
                              validSensors == baldur::sm8850::kTsensTotalSensors;
        if (sample.thermalReady) {
            int64_t value = numberProperty(thermal, "cpu0-temp-deci-c", &present);
            if (present) { sample.haveCpuPerf = true; sample.cpuPerfDeciC = int32_t(value); }
            value = numberProperty(thermal, "cpu1-temp-deci-c", &present);
            if (present) { sample.haveCpuPrime = true; sample.cpuPrimeDeciC = int32_t(value); }
            value = numberProperty(thermal, "gpu-temp-deci-c", &present);
            if (present) { sample.haveGpu = true; sample.gpuDeciC = int32_t(value); }
        }
        // The skin thermistor is an independent ADC channel: adopt a present,
        // range-checked value even when TSENS coverage is incomplete.
        int64_t skinMilli = numberProperty(thermal, "skin-mC", &present);
        if (present && skinMilli >= -40000 && skinMilli <= 125000) {
            sample.haveSkin = true;
            sample.skinMilliC = int32_t(skinMilli);
        }
        thermal->release();
    }

    if (IOService *battery = copyMatchingServiceClass("AppleSmartBattery")) {
        bool present = false;
        const int64_t centiC = numberProperty(battery, "Temperature", &present);
        if (present && centiC >= -4000 && centiC <= 12500) {
            sample.haveBattery = true;
            sample.batteryCentiC = int32_t(centiC);
        }
        battery->release();
    }

    return sample;
}

}  // namespace

class BaldurAppleSMCClient : public IOUserClient {
    OSDeclareDefaultStructors(BaldurAppleSMCClient)
public:
    IOReturn clientClose() override {
        if (!isInactive()) terminate();
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) override;
};
OSDefineMetaClassAndStructors(BaldurAppleSMCClient, IOUserClient)

IOReturn BaldurAppleSMCClient::externalMethod(uint32_t selector,
                                              IOExternalMethodArguments *args,
                                              IOExternalMethodDispatch *, OSObject *, void *) {
    if (!args) return kIOReturnBadArgument;

    baldursmc::SmcEndpointArgs request;
    request.selector = selector;
    request.input = args->structureInput;
    request.inputSize = args->structureInputSize;
    request.output = args->structureOutput;
    request.outputSize = args->structureOutputSize;
    request.scalarInputCount = args->scalarInputCount;
    request.scalarOutputCount = args->scalarOutputCount;
    request.hasInputDescriptor = args->structureInputDescriptor != nullptr;
    request.hasOutputDescriptor = args->structureOutputDescriptor != nullptr;

    const baldursmc::SmcEndpointResult result =
        baldursmc::smcTempEndpointCall(request, sampleSnapshot());
    if (result.status == baldursmc::SmcEndpointStatus::BadArgument) return kIOReturnBadArgument;
    if (result.status == baldursmc::SmcEndpointStatus::Unsupported) return kIOReturnUnsupported;
    args->structureOutputSize = result.outputSize;
    return kIOReturnSuccess;
}

class AppleSMC : public IOService {
    OSDeclareDefaultStructors(AppleSMC)
public:
    bool start(IOService *provider) override;
    using IOService::newUserClient;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) override;
};
OSDefineMetaClassAndStructors(AppleSMC, IOService)

bool AppleSMC::start(IOService *provider) {
    uint32_t baldurSkip = 0, baldurThermal = 0, baldurCpufreq = 0;
    (void)PE_parse_boot_argn("baldur-skip-legacy", &baldurSkip, sizeof(baldurSkip));
    (void)PE_parse_boot_argn("baldur-thermal", &baldurThermal, sizeof(baldurThermal));
    (void)PE_parse_boot_argn("baldur-cpufreq", &baldurCpufreq, sizeof(baldurCpufreq));
    if (baldurSkip && !baldurThermal && !baldurCpufreq) return false;
    if (!IOService::start(provider)) return false;
    registerService();
    return true;
}

IOReturn AppleSMC::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                 OSDictionary *properties, IOUserClient **handler) {
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    // Type 0 is the libSMC/SMCReader open; type 1 is powerd's client. Reads are
    // unprivileged; all writes and non-whitelisted keys are rejected.
    if (type != 0 && type != 1) return kIOReturnUnsupported;

    BaldurAppleSMCClient *client = OSTypeAlloc(BaldurAppleSMCClient);
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(owningTask, securityID, type, properties) ||
        !client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
}
