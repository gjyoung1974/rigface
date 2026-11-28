// What the app and its USB driver (RigfaceSerial) say to each other: the
// selectors of the driver's user client. Included by both.
#pragma once

#include <stdint.h>

/// The driver's service, for IOServiceNameMatching().
#define RIGFACE_SERIAL_SERVICE "RigfaceSerial"

enum {
    /// Structure in: bytes for the radio, at most kRigfaceSerialMax.
    kRigfaceSerialWrite = 0,
    /// Structure out: a RigfaceSerialData, what the radio has sent since the last read.
    kRigfaceSerialRead = 1,
    /// Asynchronous: completes when there is something to read.
    kRigfaceSerialWait = 2,
};

enum { kRigfaceSerialMax = 1022 };

struct RigfaceSerialData {
    uint16_t length;
    uint8_t bytes[kRigfaceSerialMax];
};
