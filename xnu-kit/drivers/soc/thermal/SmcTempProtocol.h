// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only AppleSMC temperature bridge wire contract. Pure C++17 so the
// selector/struct/key encoding is covered by host tests. macOS 27.3 libSMC and
// powerd send an 0x50- or 0xa8-byte SMCKeyData over selector 2; the layout,
// command numbers and result codes match drivers/soc/power/SmcChargeLimit.h in
// the legion-y700-macos reference tree (verified against libSMC.dylib).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace baldursmc {

constexpr uint32_t fourCC(char a, char b, char c, char d) {
    return (uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) |
           (uint32_t(uint8_t(c)) << 8) | uint32_t(uint8_t(d));
}

constexpr uint32_t kSmcKeyDataBytes = 0x50;
constexpr uint32_t kSmcKeyDataV2Bytes = 0xa8;
constexpr uint8_t kSmcCmdReadBytes = 5;
constexpr uint8_t kSmcCmdWriteBytes = 6;
constexpr uint8_t kSmcCmdGetKeyFromIndex = 8;
constexpr uint8_t kSmcCmdReadKeyInfo = 9;
constexpr uint8_t kSmcResultOk = 0;
constexpr uint8_t kSmcResultNotFound = 0x84;
constexpr uint8_t kSmcResultKeyIndexOutOfBounds = 0xb8;

struct SmcKeyData {
    uint32_t key;              // 0x00: FourCC as a host-order number
    uint8_t vers[6];           // 0x04
    uint8_t reserved0[2];      // 0x0a
    uint8_t pLimit[16];         // 0x0c
    uint32_t dataSize;         // 0x1c
    uint32_t dataType;         // 0x20
    uint8_t dataAttributes;    // 0x24
    uint8_t reserved1[3];      // 0x25
    uint8_t result;            // 0x28
    uint8_t status;            // 0x29
    uint8_t data8;             // 0x2a: command
    uint8_t reserved2;         // 0x2b
    uint32_t data32;           // 0x2c: enumeration index for command 8
    uint8_t bytes[32];         // 0x30
};
static_assert(sizeof(SmcKeyData) == kSmcKeyDataBytes, "AppleSMC SMCKeyData size");
static_assert(offsetof(SmcKeyData, key) == 0x00 && offsetof(SmcKeyData, dataSize) == 0x1c &&
              offsetof(SmcKeyData, dataType) == 0x20 && offsetof(SmcKeyData, result) == 0x28 &&
              offsetof(SmcKeyData, data8) == 0x2a && offsetof(SmcKeyData, data32) == 0x2c &&
              offsetof(SmcKeyData, bytes) == 0x30,
              "AppleSMC SMCKeyData layout");

constexpr uint32_t kTypeFlt = fourCC('f', 'l', 't', ' ');  // little-endian binary32
constexpr uint32_t kTypeUi32 = fourCC('u', 'i', '3', '2'); // big-endian counter (#KEY)

enum class SmcSource : uint8_t {
    Count = 0,
    CpuPerf,
    CpuPrime,
    CpuMax,
    Gpu,
    Skin,
    Battery,
};

struct SmcKeyDef {
    uint32_t key;
    uint32_t type;
    uint8_t size;
    SmcSource source;
};

// Prefix policy of Mac Performance Monitor's SMCReader (v2.9.0.317): Tp* = CPU
// die (P group), Tg* = GPU, TB* = battery, Ts*/Th* = skin/board. Stats uses the
// same FourCCs across its m1..m6/A18 tables (Tp01/Tp0D/Tp0d, Tg05/Tg0D/Tg0d,
// TC0D/TG0D all-platform diodes, TB1T battery). Both Oryon clusters are real
// CPU domains; no Te* (E-core) key is published because the tablet has no
// Apple E cluster. SMCReader averages every Tp key, so expose each domain
// twice, with one of each in the A18 Pro pair (Tp05/Tp0D). Only TC0D is max.
constexpr SmcKeyDef kSmcKeys[] = {
    {fourCC('#', 'K', 'E', 'Y'), kTypeUi32, 4, SmcSource::Count},
    {fourCC('T', 'C', '0', 'D'), kTypeFlt, 4, SmcSource::CpuMax},
    {fourCC('T', 'p', '0', '1'), kTypeFlt, 4, SmcSource::CpuPerf},
    {fourCC('T', 'p', '0', '5'), kTypeFlt, 4, SmcSource::CpuPrime},
    {fourCC('T', 'p', '0', 'D'), kTypeFlt, 4, SmcSource::CpuPerf},
    {fourCC('T', 'p', '0', 'd'), kTypeFlt, 4, SmcSource::CpuPrime},
    {fourCC('T', 'g', '0', '5'), kTypeFlt, 4, SmcSource::Gpu},
    {fourCC('T', 'g', '0', 'D'), kTypeFlt, 4, SmcSource::Gpu},
    {fourCC('T', 'g', '0', 'd'), kTypeFlt, 4, SmcSource::Gpu},
    {fourCC('T', 'G', '0', 'D'), kTypeFlt, 4, SmcSource::Gpu},
    {fourCC('T', 's', '0', '1'), kTypeFlt, 4, SmcSource::Skin},
    {fourCC('T', 'B', '1', 'T'), kTypeFlt, 4, SmcSource::Battery},
};
constexpr size_t kSmcKeyCount = sizeof(kSmcKeys) / sizeof(kSmcKeys[0]);

// One fresh thermal snapshot. CPU/GPU deci-degrees come from Sm8750Thermal and
// are only adopted when tsens-valid-sensors equals the board's full channel
// count: the driver retains the last maximum for a domain whose channels all
// fail this round. Skin is the independent board thermistor (milli-C), battery
// is AppleSmartBattery Temperature in centi-C (0.01 C).
struct SmcTempSnapshot {
    bool thermalReady = false;
    bool haveCpuPerf = false;
    bool haveCpuPrime = false;
    bool haveGpu = false;
    bool haveSkin = false;
    bool haveBattery = false;
    int32_t cpuPerfDeciC = 0;
    int32_t cpuPrimeDeciC = 0;
    int32_t gpuDeciC = 0;
    int32_t skinMilliC = 0;
    int32_t batteryCentiC = 0;
};

inline const SmcKeyDef *findSmcKey(uint32_t key) {
    for (size_t i = 0; i < kSmcKeyCount; ++i) {
        if (kSmcKeys[i].key == key) return &kSmcKeys[i];
    }
    return nullptr;
}

// Round a signed rational to IEEE-754 binary32 bits using round-to-nearest-even
// at the output spacing. Sensor ranges stay normal and small; no FP in kernel.
inline uint32_t encodeRationalFlt(int32_t numerator, uint32_t denominator) {
    if (denominator == 0) return 0;
    uint32_t sign = numerator < 0 ? 0x80000000u : 0u;
    uint64_t num = numerator < 0 ? uint64_t(-int64_t(numerator)) : uint64_t(numerator);
    if (num == 0) return sign;

    int shift = 0;
    uint64_t scaled = num;
    while (scaled / denominator < (uint64_t(1) << 23)) {
        scaled <<= 1;
        ++shift;
        if (shift > 60) return sign;
    }
    uint64_t q = scaled / denominator;
    uint64_t rem = scaled % denominator;
    if (rem * 2 > denominator || (rem * 2 == denominator && (q & 1u))) ++q;
    if (q >= (uint64_t(1) << 24)) {
        q >>= 1;
        --shift;
    }
    int biasedExponent = 23 - shift + 127;
    if (biasedExponent <= 0) return sign;
    if (biasedExponent >= 255) return sign | 0x7f800000u;
    uint32_t mantissa = uint32_t(q) & ((1u << 23) - 1u);
    return sign | (uint32_t(biasedExponent) << 23) | mantissa;
}

inline void putFltBytes(uint32_t bits, uint8_t out[4]) {
    out[0] = uint8_t(bits & 0xffu);
    out[1] = uint8_t((bits >> 8) & 0xffu);
    out[2] = uint8_t((bits >> 16) & 0xffu);
    out[3] = uint8_t((bits >> 24) & 0xffu);
}

inline bool smcSourceRational(const SmcTempSnapshot &s, SmcSource source,
                              int32_t &numerator, uint32_t &denominator) {
    switch (source) {
    case SmcSource::CpuPerf:
        if (!s.thermalReady || !s.haveCpuPerf) return false;
        numerator = s.cpuPerfDeciC; denominator = 10; return true;
    case SmcSource::CpuPrime:
        if (!s.thermalReady || !s.haveCpuPrime) return false;
        numerator = s.cpuPrimeDeciC; denominator = 10; return true;
    case SmcSource::CpuMax: {
        if (!s.thermalReady) return false;
        bool any = false;
        int32_t best = 0;
        if (s.haveCpuPerf) { best = s.cpuPerfDeciC; any = true; }
        if (s.haveCpuPrime && (!any || s.cpuPrimeDeciC > best)) { best = s.cpuPrimeDeciC; any = true; }
        if (!any) return false;
        numerator = best; denominator = 10; return true;
    }
    case SmcSource::Gpu:
        if (!s.thermalReady || !s.haveGpu) return false;
        numerator = s.gpuDeciC; denominator = 10; return true;
    case SmcSource::Skin:
        if (!s.haveSkin) return false;
        numerator = s.skinMilliC; denominator = 1000; return true;
    case SmcSource::Battery:
        if (!s.haveBattery) return false;
        numerator = s.batteryCentiC; denominator = 100; return true;
    case SmcSource::Count:
        break;
    }
    return false;
}

// Broad plausibility bounds catch a bogus integer before it reaches a monitor.
inline bool smcPlausible(SmcSource source, int32_t numerator) {
    switch (source) {
    case SmcSource::CpuPerf:
    case SmcSource::CpuPrime:
    case SmcSource::CpuMax:
    case SmcSource::Gpu:
        return numerator >= -400 && numerator <= 1250;          // -40.0..125.0 C
    case SmcSource::Skin:
        return numerator >= -40000 && numerator <= 125000;      // -40.0..125.0 C
    case SmcSource::Battery:
        return numerator >= -4000 && numerator <= 12500;        // -40.0..125.0 C
    case SmcSource::Count:
        break;
    }
    return false;
}

// Handles commands 8 (enumerate), 9 (key info) and 5 (read bytes). Returns
// false for any other command so the endpoint rejects it. Unknown/unreadable
// keys get SMC result 0x84 (NotFound), never a fabricated value.
inline bool smcTempCall(const SmcKeyData &in, SmcKeyData &out, const SmcTempSnapshot &snap) {
    out = {};
    out.data8 = in.data8;

    if (in.data8 == kSmcCmdGetKeyFromIndex) {
        if (in.data32 < kSmcKeyCount) {
            out.key = kSmcKeys[in.data32].key;
            out.result = kSmcResultOk;
        } else {
            out.result = kSmcResultKeyIndexOutOfBounds;
        }
        return true;
    }

    out.key = in.key;
    const SmcKeyDef *def = findSmcKey(in.key);
    if (def == nullptr) {
        out.result = kSmcResultNotFound;
        return true;
    }

    if (in.data8 == kSmcCmdReadKeyInfo) {
        out.dataSize = def->size;
        out.dataType = def->type;
        out.result = kSmcResultOk;
        return true;
    }

    if (in.data8 == kSmcCmdReadBytes) {
        if (def->source == SmcSource::Count) {
            const uint32_t count = uint32_t(kSmcKeyCount);
            out.bytes[0] = uint8_t((count >> 24) & 0xffu);
            out.bytes[1] = uint8_t((count >> 16) & 0xffu);
            out.bytes[2] = uint8_t((count >> 8) & 0xffu);
            out.bytes[3] = uint8_t(count & 0xffu);
            out.dataSize = 4;
            out.result = kSmcResultOk;
            return true;
        }
        int32_t numerator = 0;
        uint32_t denominator = 1;
        if (!smcSourceRational(snap, def->source, numerator, denominator) ||
            !smcPlausible(def->source, numerator)) {
            out.result = kSmcResultNotFound;
            return true;
        }
        putFltBytes(encodeRationalFlt(numerator, denominator), out.bytes);
        out.dataSize = def->size;
        out.result = kSmcResultOk;
        return true;
    }

    return false;
}

enum class SmcEndpointStatus : uint8_t { Ok, BadArgument, Unsupported };

struct SmcEndpointArgs {
    uint32_t selector = 0;
    const void *input = nullptr;
    uint32_t inputSize = 0;
    void *output = nullptr;
    uint32_t outputSize = 0;
    uint32_t scalarInputCount = 0;
    uint32_t scalarOutputCount = 0;
    bool hasInputDescriptor = false;
    bool hasOutputDescriptor = false;
    bool active = true;
};

struct SmcEndpointResult {
    SmcEndpointStatus status = SmcEndpointStatus::Ok;
    uint32_t outputSize = 0;
};

// Selector 0/1 are open/close no-ops; selector 2 carries a matching 0x50- or
// 0xa8-byte SmcKeyData. No scalar arguments, descriptors or mismatched sizes.
inline SmcEndpointResult smcTempEndpointCall(const SmcEndpointArgs &args,
                                             const SmcTempSnapshot &snap) {
    SmcEndpointResult result;
    if (!args.active || args.scalarInputCount || args.scalarOutputCount ||
        args.hasInputDescriptor || args.hasOutputDescriptor) {
        result.status = SmcEndpointStatus::BadArgument;
        return result;
    }
    if (args.selector == 0 || args.selector == 1) {
        if (args.inputSize || args.outputSize) result.status = SmcEndpointStatus::BadArgument;
        return result;
    }
    if (args.selector != 2) {
        result.status = SmcEndpointStatus::Unsupported;
        return result;
    }
    const bool validSize = args.input != nullptr && args.output != nullptr &&
                           args.inputSize == args.outputSize &&
                           (args.inputSize == kSmcKeyDataBytes ||
                            args.inputSize == kSmcKeyDataV2Bytes);
    if (!validSize) {
        result.status = SmcEndpointStatus::BadArgument;
        return result;
    }

    SmcKeyData in, out;
    memcpy(&in, args.input, sizeof(in));
    if (in.data8 == kSmcCmdWriteBytes) {
        result.status = SmcEndpointStatus::Unsupported;
        return result;
    }
    if (!smcTempCall(in, out, snap)) {
        result.status = SmcEndpointStatus::Unsupported;
        return result;
    }
    memset(args.output, 0, args.outputSize);
    memcpy(args.output, &out, sizeof(out));
    result.outputSize = args.outputSize;
    return result;
}

}  // namespace baldursmc
