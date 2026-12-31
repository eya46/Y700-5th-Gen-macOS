// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the AppleSMC temperature bridge wire contract: key table,
// SMCKeyData commands 8/9/5, flt/#KEY encoding, invalid-sensor handling and
// selector/size validation.
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <initializer_list>

#include "../SmcTempProtocol.h"

using namespace baldursmc;

static float leFloat(const uint8_t bytes[4]) {
    uint32_t bits = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) |
                    (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

static SmcKeyData keyCommand(uint32_t key, uint8_t command) {
    SmcKeyData in{};
    in.key = key;
    in.data8 = command;
    return in;
}

static uint8_t readResult(uint32_t key, const SmcTempSnapshot &snap, SmcKeyData &out) {
    SmcKeyData in = keyCommand(key, kSmcCmdReadBytes);
    assert(smcTempCall(in, out, snap));
    return out.result;
}

static float readFloat(uint32_t key, const SmcTempSnapshot &snap) {
    SmcKeyData out{};
    assert(readResult(key, snap, out) == kSmcResultOk);
    assert(out.dataSize == 4);
    return leFloat(out.bytes);
}

static void testKeyTable() {
    assert(kSmcKeyCount == 12);
    assert(kSmcKeys[0].key == fourCC('#', 'K', 'E', 'Y'));
    for (size_t i = 0; i < kSmcKeyCount; ++i) {
        assert(kSmcKeys[i].size == 4);
        assert(kSmcKeys[i].type == kTypeFlt || kSmcKeys[i].type == kTypeUi32);
        for (size_t j = i + 1; j < kSmcKeyCount; ++j)
            assert(kSmcKeys[i].key != kSmcKeys[j].key);
    }
    assert(findSmcKey(fourCC('T', 'p', '0', '1')) != nullptr);
    assert(findSmcKey(fourCC('T', 'e', '0', '1')) == nullptr);  // no fake E-core key
}

static void testEnumerationAndInfo() {
    SmcTempSnapshot snap;
    for (uint32_t i = 0; i < kSmcKeyCount; ++i) {
        SmcKeyData in = keyCommand(0, kSmcCmdGetKeyFromIndex);
        in.data32 = i;
        SmcKeyData out{};
        assert(smcTempCall(in, out, snap));
        assert(out.result == kSmcResultOk);
        assert(out.key == kSmcKeys[i].key);
    }
    SmcKeyData in = keyCommand(0, kSmcCmdGetKeyFromIndex);
    in.data32 = uint32_t(kSmcKeyCount);
    SmcKeyData out{};
    assert(smcTempCall(in, out, snap));
    assert(out.result == kSmcResultKeyIndexOutOfBounds);

    for (const SmcKeyDef &def : kSmcKeys) {
        SmcKeyData infoOut{};
        assert(smcTempCall(keyCommand(def.key, kSmcCmdReadKeyInfo), infoOut, snap));
        assert(infoOut.result == kSmcResultOk);
        assert(infoOut.dataSize == def.size);
        assert(infoOut.dataType == def.type);
    }

    SmcKeyData missing{};
    assert(smcTempCall(keyCommand(fourCC('X', 'X', '0', '0'), kSmcCmdReadKeyInfo), missing, snap));
    assert(missing.result == kSmcResultNotFound);
}

static void testValidSnapshotValues() {
    // 2026-12-31 real readings: cpu0 53.2, cpu1 65.3, gpu 42.4, skin 38.138 C,
    // battery 26.50 C, all 55 TSENS channels valid.
    SmcTempSnapshot snap;
    snap.thermalReady = true;
    snap.haveCpuPerf = true;  snap.cpuPerfDeciC = 532;
    snap.haveCpuPrime = true; snap.cpuPrimeDeciC = 653;
    snap.haveGpu = true;      snap.gpuDeciC = 424;
    snap.haveSkin = true;     snap.skinMilliC = 38138;
    snap.haveBattery = true;  snap.batteryCentiC = 2650;

    assert(std::fabs(readFloat(fourCC('T', 'p', '0', '1'), snap) - 53.2f) < 0.01f);
    assert(std::fabs(readFloat(fourCC('T', 'p', '0', '5'), snap) - 65.3f) < 0.01f);
    assert(std::fabs(readFloat(fourCC('T', 'p', '0', 'D'), snap) - 53.2f) < 0.01f);
    // Mac Performance Monitor takes the mean of the enumerated Tp readings.
    for (bool primeHotter : {true, false}) {
        SmcTempSnapshot sample = snap;
        sample.cpuPerfDeciC = primeHotter ? 532 : 653;
        sample.cpuPrimeDeciC = primeHotter ? 653 : 532;
        float total = 0;
        unsigned count = 0;
        for (const auto &def : kSmcKeys) {
            if ((def.key >> 16) != (fourCC('T', 'p', 0, 0) >> 16)) continue;
            total += readFloat(def.key, sample);
            ++count;
        }
        assert(count && std::fabs(total / count - 59.25f) < 0.01f);
        assert(std::fabs(readFloat(fourCC('T', 'C', '0', 'D'), sample) - 65.3f) < 0.01f);
    }
    for (uint32_t key : {fourCC('T', 'g', '0', '5'), fourCC('T', 'g', '0', 'D'),
                         fourCC('T', 'g', '0', 'd'), fourCC('T', 'G', '0', 'D')})
        assert(std::fabs(readFloat(key, snap) - 42.4f) < 0.01f);
    assert(std::fabs(readFloat(fourCC('T', 's', '0', '1'), snap) - 38.138f) < 0.001f);
    assert(std::fabs(readFloat(fourCC('T', 'B', '1', 'T'), snap) - 26.5f) < 0.01f);

    SmcKeyData countOut{};
    assert(readResult(fourCC('#', 'K', 'E', 'Y'), snap, countOut) == kSmcResultOk);
    assert(countOut.dataSize == 4);
    uint32_t count = uint32_t(countOut.bytes[0]) << 24 | uint32_t(countOut.bytes[1]) << 16 |
                     uint32_t(countOut.bytes[2]) << 8 | uint32_t(countOut.bytes[3]);
    assert(count == kSmcKeyCount);

    // Integer encoder must match the host compiler's binary32 rounding.
    const int32_t rationals[][2] = {{532, 10}, {653, 10}, {424, 10}, {38138, 1000}, {2650, 100}};
    for (auto &r : rationals) {
        uint32_t bits = encodeRationalFlt(r[0], uint32_t(r[1]));
        float expected = float(r[0]) / float(r[1]);
        uint32_t expectedBits;
        std::memcpy(&expectedBits, &expected, 4);
        assert(bits == expectedBits);
    }
}

static void testInvalidAndPartialSnapshots() {
    SmcTempSnapshot empty;
    for (uint32_t key : {fourCC('T', 'p', '0', '1'), fourCC('T', 'p', '0', '5'),
                         fourCC('T', 'C', '0', 'D'), fourCC('T', 'g', '0', 'D')}) {
        SmcKeyData out{};
        assert(readResult(key, empty, out) == kSmcResultNotFound);
    }
    // Metadata and enumeration stay available before the first valid sample.
    SmcKeyData info{};
    assert(smcTempCall(keyCommand(fourCC('T', 'p', '0', '1'), kSmcCmdReadKeyInfo), info, empty));
    assert(info.result == kSmcResultOk);

    SmcTempSnapshot partial;  // ADC domains work even if TSENS coverage is incomplete.
    partial.haveSkin = true; partial.skinMilliC = 34736;
    partial.haveBattery = true; partial.batteryCentiC = 2650;
    assert(std::fabs(readFloat(fourCC('T', 's', '0', '1'), partial) - 34.736f) < 0.001f);
    assert(std::fabs(readFloat(fourCC('T', 'B', '1', 'T'), partial) - 26.5f) < 0.01f);
    SmcKeyData out{};
    assert(readResult(fourCC('T', 'p', '0', '1'), partial, out) == kSmcResultNotFound);

    SmcTempSnapshot oneCluster;
    oneCluster.thermalReady = true;
    oneCluster.haveCpuPerf = true; oneCluster.cpuPerfDeciC = 532;
    assert(std::fabs(readFloat(fourCC('T', 'p', '0', '1'), oneCluster) - 53.2f) < 0.01f);
    assert(readResult(fourCC('T', 'p', '0', '5'), oneCluster, out) == kSmcResultNotFound);
    assert(readResult(fourCC('T', 'p', '0', 'd'), oneCluster, out) == kSmcResultNotFound);
    assert(std::fabs(readFloat(fourCC('T', 'p', '0', 'D'), oneCluster) - 53.2f) < 0.01f);
    assert(std::fabs(readFloat(fourCC('T', 'C', '0', 'D'), oneCluster) - 53.2f) < 0.01f);

    SmcTempSnapshot bogus;
    bogus.thermalReady = true;
    bogus.haveGpu = true; bogus.gpuDeciC = 99999;  // implausible
    assert(readResult(fourCC('T', 'g', '0', 'D'), bogus, out) == kSmcResultNotFound);
}

static void testEndpointValidation() {
    SmcTempSnapshot snap;
    snap.thermalReady = true;
    snap.haveGpu = true; snap.gpuDeciC = 424;

    alignas(8) uint8_t inBuf[kSmcKeyDataBytes] = {};
    alignas(8) uint8_t outBuf[kSmcKeyDataBytes] = {};
    SmcKeyData in = keyCommand(fourCC('T', 'g', '0', 'D'), kSmcCmdReadBytes);
    std::memcpy(inBuf, &in, sizeof(in));

    SmcEndpointArgs args;
    args.selector = 2;
    args.input = inBuf; args.inputSize = sizeof(inBuf);
    args.output = outBuf; args.outputSize = sizeof(outBuf);
    SmcEndpointResult result = smcTempEndpointCall(args, snap);
    assert(result.status == SmcEndpointStatus::Ok);
    assert(result.outputSize == kSmcKeyDataBytes);
    SmcKeyData out;
    std::memcpy(&out, outBuf, sizeof(out));
    assert(out.result == kSmcResultOk);
    assert(std::fabs(leFloat(out.bytes) - 42.4f) < 0.01f);

    // macOS powerd/libSMC also send the 0xa8-byte V2 structure.
    alignas(8) uint8_t inBig[kSmcKeyDataV2Bytes] = {};
    alignas(8) uint8_t outBig[kSmcKeyDataV2Bytes] = {};
    std::memcpy(inBig, &in, sizeof(in));
    args.input = inBig; args.inputSize = sizeof(inBig);
    args.output = outBig; args.outputSize = sizeof(outBig);
    result = smcTempEndpointCall(args, snap);
    assert(result.status == SmcEndpointStatus::Ok);
    assert(result.outputSize == kSmcKeyDataV2Bytes);

    args.input = inBuf; args.inputSize = 79;
    args.output = outBuf; args.outputSize = 79;
    assert(smcTempEndpointCall(args, snap).status == SmcEndpointStatus::BadArgument);

    args.input = inBuf; args.inputSize = 80;
    args.output = outBuf; args.outputSize = 80;
    args.scalarInputCount = 1;
    assert(smcTempEndpointCall(args, snap).status == SmcEndpointStatus::BadArgument);
    args.scalarInputCount = 0;
    args.hasOutputDescriptor = true;
    assert(smcTempEndpointCall(args, snap).status == SmcEndpointStatus::BadArgument);
    args.hasOutputDescriptor = false;

    args.selector = 3;
    assert(smcTempEndpointCall(args, snap).status == SmcEndpointStatus::Unsupported);
    args.selector = 0; args.input = nullptr; args.output = nullptr;
    args.inputSize = 0; args.outputSize = 0;
    assert(smcTempEndpointCall(args, snap).status == SmcEndpointStatus::Ok);
    args.inputSize = 80;
    assert(smcTempEndpointCall(args, snap).status == SmcEndpointStatus::BadArgument);

    SmcKeyData writeIn = keyCommand(fourCC('T', 'g', '0', 'D'), kSmcCmdWriteBytes);
    std::memcpy(inBuf, &writeIn, sizeof(writeIn));
    args.selector = 2; args.input = inBuf; args.inputSize = 80;
    args.output = outBuf; args.outputSize = 80;
    assert(smcTempEndpointCall(args, snap).status == SmcEndpointStatus::Unsupported);
}

int main() {
    testKeyTable();
    testEnumerationAndInfo();
    testValidSnapshotValues();
    testInvalidAndPartialSnapshots();
    testEndpointValidation();
    std::puts("PASS: smc-temp bridge protocol (keys, 8/9/5, flt encoding, validity, endpoint)");
    return 0;
}
