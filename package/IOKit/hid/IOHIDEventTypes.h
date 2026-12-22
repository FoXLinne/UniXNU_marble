/* Minimal kernel-facing declarations used by the retained IOHIDFamily ABI.
 * The 24B119 SDK snapshot does not ship this private header, while IOHIDEvent
 * itself is available and its factory ABI is stable. */
#pragma once
#include <stdint.h>
typedef uint32_t IOHIDEventType;
typedef uint32_t IOHIDEventField;
typedef uint32_t IOHIDEventPhaseBits;
typedef uint32_t IOHIDMotionType;
typedef uint32_t IOHIDMotionPath;
typedef uint32_t IOHIDBiometricEventType;
typedef uint32_t IOHIDDigitizerTransducerType;
typedef uint32_t IOHIDGenericGestureType;
typedef uint32_t IOHIDPowerType;
typedef uint32_t IOHIDPowerSubType;
typedef uint32_t IOHIDUnicodeEncodingType;
typedef uint32_t IOHIDEventTimestampType;
typedef uint32_t IOHIDProximityDetectionMask;
typedef double IOHIDDouble;
enum { kIOHIDEventTypeNULL = 0, kIOHIDEventTypeAmbientLightSensor = 8 };
enum { kIOHIDEventOptionContinuousTime = 1u << 0 };
