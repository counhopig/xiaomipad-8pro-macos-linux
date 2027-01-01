// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Nanosic WN8030 keyboard-cover controller as piano (Xiaomi Pad 8 Pro) wires it: the message codec only (no I/O, no waits), so
// tests/keyboard_host.cpp runs all of it on the host.
//
// The controller is an MCU on I2C (client 0x4c on i2c@a98000, QUP1 SE6) whose boot ROM takes a RAM image (MCU_Upgrade.bin) over I2C at
// every power-up; the firmware then raises GPIO97 for each 68-byte frame it has and the host reads it from register 0x4c. Facts and
// their sources (package/PianoKeyboard/UPSTREAM):
//   boot ROM: commands {0x5c, cmd} (0x04 id, 0x05 state, 0x08 verify, 0x09 boot), the id/state read back from register 0x5c; id 0xc8,
//     states 0 idle, 1 header taken, 3 image verified; the header {0x5c, 0x06, ...65 bytes} and 503-byte data blocks
//     {0x5c, 0x07, offset BE32, length BE32, data, zero padding to 512}            (UniXNU-sheng Wn8030.c, Project-SunUEFI PianoPogoMcu.c)
//   runtime commands: 66 bytes {0x32, 0, 0x4e, 0x31, 0x80, 0x38, cmd, 1, value, sum8 of bytes 2..8, zeros} written to register 0x4c on
//     piano (0x5c on sheng)                                                       (SunUEFI PianoPogoMcu.c; the v1.1.0 Linux module, spec)
//   piano frames: byte 0 & 0x7f = 0x57, byte 2 a frame type (0 = nothing; 0x39, 0x4a, 0x5b or 0x6c), then reports packed from byte 3,
//     each sized by its ID: 0x02 mouse 8, 0x05 keyboard 9, 0x06 consumer 5, 0x19 touchpad 27, 0x22 vendor 16, 0x23 vendor 32, 0x24 and
//     0x26 vendor to the end of the frame; ID 0 ends the frame. A frame with reports means "read again".  (the v1.1.0 Linux module, spec)
//   frame trailer: byte 67 = the byte sum of bytes 2..66, and a vendor message {id, ?, 0x38, 0x80, kind, length, payload} ends in the
//     byte sum of its bytes 0..5+length (both seen on every captured frame, 2026-11-11; Linux checks neither, nor does this driver:
//     a mismatch is only counted, frameSumOk)
//   reports: keyboard {5, modifiers, 0, six usages}; consumer {6, usage LE16, 2 more bytes}; mouse {2, buttons, X, Y, wheel: LE16
//     relative}; touchpad {0x19, buttons (bit 0 left, 1 right), three fingers of {flags (bit 0 tip, 1 in range, 2 confidence), contact
//     id, 2 unused bytes, X LE16 0..3199, Y LE16 0..2135}, contact count}   (the module's piano HID descriptors, decoded; spec)
//   vendor messages: {id, ?, 0x38, 0x80, kind, length, payload...}, at least 12 bytes: kind 0xa2 attach (byte 9 bit 0: the cover is
//     on, as the v1.1.0 module reads it; captured 0x23), 0x64 accelerometer, 0x24 / 0x31 / 0x32 authentication (0x24's byte 6: 0x00
//     or 0x01 a first request, 0x64 a repeated one; unanswered by default, as piano's Ubuntu and UniXNU-sheng run; authInit/authS3t1
//     below on request). Seen on piano 2026-11-11 (logs/usb-console/20261111-084701-port0.txt), meaning inferred: after each
//     command the cover sends kind 0xf0 {command, 0} (an acknowledgement) and then the command's own kind {value} (its state:
//     0x21 01, 0x25 01, 0x2e fc); 0x28 {01} with each keyboard-power command; 0xa4 and 0x01 (byte 1 0x30) before and after attach
//   the keyboard report goes to the host as the controller sends it, except: an ErrorRollOver report (a key slot 1..3) keeps the
//     previous keys (what Linux's HID core does with it), and piano-keyboard-fnrow=1 makes Right Ctrl + 1..0 - = into F1..F12 (the
//     newer Linux port's "missing Fn layer"; v1.1.0 passes the keys through, which is the default here)
#ifndef PIANO_KEYBOARD_WN8030_H
#define PIANO_KEYBOARD_WN8030_H
#include <stddef.h>
#include <stdint.h>

#include "MtHid.h"                 // the multitouch frame and feature-answer model (piano-keyboard-mt=1)

namespace pianokeyboard {

constexpr uint8_t kAddress = 0x4c, kRegBoot = 0x5c, kRegRuntime = 0x4c;
constexpr unsigned kFrameBytes = 68;
constexpr uint8_t kBootId = 0xc8;
enum : uint8_t { kRomId = 0x04, kRomState = 0x05, kRomHeader = 0x06, kRomData = 0x07, kRomVerify = 0x08, kRomBoot = 0x09 };
enum : uint8_t { kStateIdle = 0, kStateHeader = 1, kStateVerified = 3 };

// The RAM image: "NANO IC" header at 0x7fc0 (code size LE32 at +48, its byte sum LE32 at +52), the code from 0x8000.
constexpr uint32_t kImageHeader = 0x7fc0, kImageCode = 0x8000, kImageMaxCode = 0x10000;
constexpr unsigned kHeaderWire = 66, kDataWire = 513, kDataChunk = 503, kCommandWire = 67;   // the register byte included

enum : uint8_t { kCmdQueryVersion = 0x01, kCmdTouchpad = 0x21, kCmdBacklight = 0x23, kCmdKeyboardPower = 0x25,
                 kCmdIndicator = 0x2e, kCmdEdgeFilter = 0x52, kCmdQueryAttach = 0xa1 };
enum : uint8_t { kLedCapsOn = 0xfd, kLedCapsOff = 0xfc, kLedMicOn = 0xf7, kLedMicOff = 0xf3 };

enum : uint8_t { kIdMouse = 0x02, kIdKeyboard = 0x05, kIdConsumer = 0x06, kIdTouchpad = 0x19 };
constexpr unsigned kKeyboardBytes = 9, kConsumerBytes = 3, kMouseBytes = 8, kTouchpadBytes = 27, kFingers = 3;
constexpr unsigned kTouchXMax = 3199, kTouchYMax = 2135;

// An event dispatched during an I2C read can be newer than the poll's timestamp.
inline uint64_t elapsedMs(uint64_t now, uint64_t since) { return now > since ? now - since : 0; }

inline uint8_t sum8(const uint8_t *p, unsigned n)
{
  uint8_t s = 0;
  for (unsigned i = 0; i < n; ++i) s = uint8_t(s + p[i]);
  return s;
}
inline uint32_t le32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
inline uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
inline void putLe16(uint8_t *p, uint32_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
inline void putLe32(uint8_t *p, uint32_t v) { putLe16(p, v); putLe16(p + 2, v >> 16); }
inline void putBe32(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
inline void zero(uint8_t *p, unsigned n) { for (unsigned i = 0; i < n; ++i) p[i] = 0; }

// ---------------------------------------------------------------------------------------------------------------- the RAM image
// 0 and the code size, or the failed check: -1 size, -2 magic, -3 code size (zero, over 64 KiB, not a whole word, past the file),
// -4 the header's byte sum of the code.
inline int imageCheck(const uint8_t *image, uint32_t size, uint32_t *codeBytes)
{
  static const uint8_t magic[7] = {'N', 'A', 'N', 'O', ' ', 'I', 'C'};
  if (!image || size < kImageCode + 4) return -1;
  const uint8_t *h = image + kImageHeader;
  for (unsigned i = 0; i < 7; ++i)
    if (h[i] != magic[i]) return -2;
  const uint32_t code = le32(h + 48);
  if (!code || code > kImageMaxCode || (code & 3) || code > size - kImageCode) return -3;
  uint32_t sum = 0;
  for (uint32_t i = 0; i < code; ++i) sum += image[kImageCode + i];
  if (sum != le32(h + 52)) return -4;
  *codeBytes = code;
  return 0;
}

// {0x5c, 0x06, magic[7], chip 0x8140, source 0x2345, destination 0x40, code size, entry, pid/vid, version, ..., the code's word sum
// at +53, the byte sum of bytes 1..63 at +64}: 66 bytes.
inline void headerCommand(uint8_t out[kHeaderWire], const uint8_t *image, uint32_t codeBytes)
{
  const uint8_t *h = image + kImageHeader;
  zero(out, kHeaderWire);
  out[0] = kRegBoot;
  uint8_t *c = out + 1;
  c[0] = kRomHeader;
  for (unsigned i = 0; i < 7; ++i) c[1 + i] = h[i];
  putLe16(c + 8, 0x8140);
  putLe32(c + 10, 0x2345);
  putLe32(c + 14, 0x40);
  putLe32(c + 18, codeBytes);
  for (unsigned i = 0; i < 4; ++i) c[22 + i] = h[21 + i];   // entry point
  for (unsigned i = 0; i < 4; ++i) c[26 + i] = h[25 + i];   // product and vendor id
  c[30] = h[29];
  c[31] = h[30];                                            // version
  uint32_t words = 0;
  for (uint32_t i = 0; i < codeBytes; i += 4) words += le32(image + kImageCode + i);
  putLe32(c + 53, words);
  c[64] = sum8(c + 1, 63);
}

// The data block for the code at offset: 513 bytes to write; returns the code bytes it carries (0: offset past the end).
inline unsigned dataCommand(uint8_t out[kDataWire], const uint8_t *image, uint32_t codeBytes, uint32_t offset)
{
  if (offset >= codeBytes) return 0;
  const unsigned n = codeBytes - offset < kDataChunk ? codeBytes - offset : kDataChunk;
  zero(out, kDataWire);
  out[0] = kRegBoot;
  out[1] = kRomData;
  putBe32(out + 2, offset);
  putBe32(out + 6, n);
  for (unsigned i = 0; i < n; ++i) out[10 + i] = image[kImageCode + offset + i];
  return n;
}

// A runtime message with its register byte, 67 bytes to write: {0x32, 0, channel, source, 0x80, destination, cmd, length, payload, the byte
// sum of bytes 2.. up to the payload's end}. Channel 0x4e carries the control commands, 0x4f the authentication messages. Returns
// false for a payload over 57 bytes.
constexpr uint8_t kChannelControl = 0x4e, kChannelAuth = 0x4f;
inline bool message(uint8_t out[kCommandWire], uint8_t channel, uint8_t cmd, const uint8_t *payload, unsigned length,
                    uint8_t source = 0x31, uint8_t destination = 0x38)
{
  if (length > kCommandWire - 10) return false;
  zero(out, kCommandWire);
  out[0] = kRegRuntime;
  uint8_t *f = out + 1;
  f[0] = 0x32; f[2] = channel; f[3] = source; f[4] = 0x80; f[5] = destination;
  f[6] = cmd; f[7] = uint8_t(length);
  for (unsigned i = 0; i < length; ++i) f[8 + i] = payload[i];
  f[8 + length] = sum8(f + 2, 6 + length);
  return true;
}
// A control command of one value byte.
inline void command(uint8_t out[kCommandWire], uint8_t cmd, uint8_t value) { message(out, kChannelControl, cmd, &value, 1); }

// Authentication, as the Linux driver answers when its userspace helper has /dev/nanosic_auth open (without it, as on piano's Ubuntu
// v1.1.0, it answers nothing): the cover's request (vendor kind 0x24) gets the init {0x31, "MIAUTH"}; the cover's init reply (0x31,
// its 16-byte UID at +8) gets {0x32: key meta 00 00 00 02, a fixed 16-byte host challenge} ("offline auth"); the cover's challenge
// (0x32, 16 bytes at +22) needs a 16-byte token {0x33} that only the helper computes (a secret this driver does not have).
enum : uint8_t { kAuthInit = 0x31, kAuthS3t1 = 0x32, kAuthS5t1 = 0x33 };
inline void authInit(uint8_t out[kCommandWire])
{
  static const uint8_t miauth[6] = {'M', 'I', 'A', 'U', 'T', 'H'};
  message(out, kChannelAuth, kAuthInit, miauth, sizeof miauth);
}
inline void authS3t1(uint8_t out[kCommandWire])
{
  static const uint8_t payload[20] = {0x00, 0x00, 0x00, 0x02, 0x80, 0x3d, 0x84, 0x36, 0x29, 0x82, 0xde, 0x6a,
                                      0x0e, 0x68, 0x1d, 0x3d, 0x6b, 0x32, 0xa5, 0xa6};
  message(out, kChannelAuth, kAuthS3t1, payload, sizeof payload);
}

struct Command {
  uint8_t cmd, value;
  const char *what;
  uint8_t destination = 0x38;

  void encode(uint8_t wire[kCommandWire]) const
  {
    switch (cmd) {
    case kCmdQueryVersion:
      message(wire, kChannelControl, cmd, &value, 1, 0x30, destination);
      break;
    case kCmdEdgeFilter: {
      static constexpr uint8_t params[] = {0x20, 0x34, 0x62, 0xa0, 0x09, 0xbe};
      message(wire, kChannelControl, cmd, params, sizeof params);
      break;
    }
    case kAuthInit: authInit(wire); break;
    default: command(wire, cmd, value); break;
    }
  }
};

// Keep the power-on and attach refresh first for 0x43, then use the additional steps from the stock Android attach capture
// (android-ref-20261120, 01-dmesg.txt:11138-11161). Other states keep the usual LED, touchpad and backlight order.
constexpr uint8_t kAndroidAttachState = 0x43;
constexpr unsigned kMaxAttachCommands = 10;
inline unsigned attachCommands(bool caps, uint32_t touchpad, uint32_t backlight, Command (&out)[kMaxAttachCommands],
                               uint8_t attachState = 0)
{
  const bool android = attachState == kAndroidAttachState;
  unsigned n = 0;
  out[n++] = {kCmdKeyboardPower, 1, "keyboard power"};
  if (android) {
    out[n++] = {kCmdQueryAttach, 1, "refresh cover attach state (0x43)"};
    out[n++] = {kCmdQueryVersion, 0, "MCU version query", 0x18};
    if (touchpad != 2) out[n++] = {kCmdTouchpad, uint8_t(touchpad), "touchpad"};
    out[n++] = {kCmdEdgeFilter, 0, "edge-filter parameters"};
  }
  out[n++] = {kCmdIndicator, caps ? kLedCapsOn : kLedCapsOff, "caps lock LED"};
  if (android) {
    out[n++] = {kAuthInit, 0, "proactive MIAUTH init"};
    out[n++] = {kCmdQueryVersion, 0, "keyboard identity query"};
  } else if (touchpad != 2) {
    out[n++] = {kCmdTouchpad, uint8_t(touchpad), "touchpad"};
  }
  out[n++] = {kCmdIndicator, kLedMicOff, "mic LED"};
  if (backlight <= 100) out[n++] = {kCmdBacklight, uint8_t(backlight), "backlight"};
  return n;
}

// ---------------------------------------------------------------------------------------------------------------------- frames
struct Report {
  uint8_t id, length;   // length in the frame, ID included
  const uint8_t *bytes;
};
enum class Frame : uint8_t { empty, reports, badMagic, badType, unknownId, overrun };
inline const char *frameName(Frame f)
{
  switch (f) {
  case Frame::empty: return "empty";
  case Frame::reports: return "reports";
  case Frame::badMagic: return "bad magic";
  case Frame::badType: return "bad frame type";
  case Frame::unknownId: return "unknown report id";
  case Frame::overrun: return "report past the frame";
  }
  return "?";
}

// The size of a report in a piano frame by its ID (0: not a known ID); rest is what is left of the frame.
inline unsigned reportSize(uint8_t id, unsigned rest)
{
  switch (id) {
  case kIdMouse: return kMouseBytes;
  case kIdKeyboard: return kKeyboardBytes;
  case kIdConsumer: return 5;
  case kIdTouchpad: return kTouchpadBytes;
  case 0x22: return 16;
  case 0x23: return 32;
  case 0x24: case 0x26: return rest;
  default: return 0;
  }
}

// The frame's trailer checksum (byte 67 = sum8 of bytes 2..66), seen on the captured frames; not a condition for anything.
inline bool frameSumOk(const uint8_t frame[kFrameBytes]) { return sum8(frame + 2, kFrameBytes - 3) == frame[kFrameBytes - 1]; }

// Splits one frame into its reports (at most capacity). The last byte belongs to the transport checksum.
inline Frame unpackFrame(const uint8_t frame[kFrameBytes], Report *out, unsigned capacity, unsigned *count,
                         bool *truncatedTouch = nullptr)
{
  if (truncatedTouch) *truncatedTouch = false;
  *count = 0;
  if (frame[0] == 0x00 || frame[0] == 0xff) return Frame::empty;   // nothing pending (a read without an edge)
  if ((frame[0] & 0x7f) != 0x57) return Frame::badMagic;
  const uint8_t type = frame[2];
  if (!type) return Frame::empty;
  if (type != 0x39 && type != 0x4a && type != 0x5b && type != 0x6c) return Frame::badType;
  constexpr unsigned end = kFrameBytes - 1;
  for (unsigned at = 3; at < end && frame[at];) {
    const unsigned size = reportSize(frame[at], end - at);
    if (!size) return Frame::unknownId;
    if (size > end - at) {
      if (truncatedTouch) *truncatedTouch = frame[at] == kIdTouchpad;
      return Frame::overrun;
    }
    if (*count < capacity) out[(*count)++] = {frame[at], uint8_t(size), frame + at};
    at += size;
  }
  return *count ? Frame::reports : Frame::empty;
}

enum class Vendor : uint8_t { none, attach, accel, authRequest, authInit, authChallenge, ack, state, other };
inline const char *vendorName(Vendor v)
{
  switch (v) {
  case Vendor::none: return "-";
  case Vendor::attach: return "attach";
  case Vendor::accel: return "accelerometer";
  case Vendor::authRequest: return "auth request";
  case Vendor::authInit: return "auth init";
  case Vendor::authChallenge: return "auth challenge";
  case Vendor::ack: return "command ack";
  case Vendor::state: return "command state";
  case Vendor::other: return "other";
  }
  return "?";
}
// A vendor message (IDs 0x22, 0x23, 0x24, 0x26): its kind and, for an attach message, the state (1 on, 0 off). Under 12 bytes or
// without the 0x38 0x80 route it is "other" (Linux ignores those). Ubuntu's WN8030 driver calls byte 9 bit 0 the MCU connected
// bit; SW_TABLET_MODE is its inverse.
inline bool connectedBit(uint8_t state) { return (state & 1u) != 0; }
// Only a2 carries the attach verdict. 0x03 is still probing and the 0x28 hello
// alone says nothing about whether this cover remains usable.
enum class KeyboardLink : uint8_t { detached, ok, failed };
inline KeyboardLink keyboardLink(uint8_t state)
{
  if (!connectedBit(state)) return KeyboardLink::detached;
  if (state & 0x30) return KeyboardLink::ok;
  return state & 0x40 ? KeyboardLink::failed : KeyboardLink::detached;
}
inline const char *linkName(KeyboardLink link)
{
  return link == KeyboardLink::ok ? "ok" : link == KeyboardLink::failed ? "failed" : "detached";
}
inline bool tabletMode(uint8_t state) { return !connectedBit(state); }
// The Ubuntu DT describes the folio switch as GPIO_ACTIVE_LOW: the idle/open level is high.
// Keep this conversion in the portable header so the host tests cover the polarity used by the
// MMIO driver as well as the WN8030 report decoder.
inline bool hallOpenFromRaw(uint32_t raw, bool activeLow) { return activeLow ? (raw & 1u) != 0 : (raw & 1u) == 0; }
// The Android queries come back with the same 0x30 route and kind 0x01.
inline const char *versionReply(const Report &r)
{
  if (r.id != 0x22 && r.id != 0x23 && r.id != 0x24 && r.id != 0x26) return nullptr;
  if (r.length < 7 || r.bytes[1] != 0x30 || r.bytes[3] != 0x80 || r.bytes[4] != kCmdQueryVersion) return nullptr;
  if (r.bytes[2] == 0x18) return "MCU version";
  if (r.bytes[2] == 0x38) return "keyboard identity";
  return nullptr;
}

inline Vendor vendorKind(const Report &r, int *attached)
{
  *attached = -1;
  if (r.id != 0x22 && r.id != 0x23 && r.id != 0x24 && r.id != 0x26) return Vendor::none;
  if (r.length < 12 || r.bytes[2] != 0x38 || r.bytes[3] != 0x80) return Vendor::other;
  switch (r.bytes[4]) {
  case 0xa2: *attached = connectedBit(r.bytes[9]) ? 1 : 0; return Vendor::attach;
  case 0x64: return Vendor::accel;
  case 0x24: return Vendor::authRequest;
  case 0x31: return Vendor::authInit;
  case 0x32: return Vendor::authChallenge;
  case 0xf0: return Vendor::ack;
  case kCmdTouchpad: case kCmdBacklight: case kCmdKeyboardPower: case kCmdIndicator: return Vendor::state;
  default: return Vendor::other;
  }
}
// Whether a vendor message carries authentication material (the cover's UID, a challenge): never logged in full.
inline bool authPayload(const Report &r)
{
  int attached;
  const Vendor v = vendorKind(r, &attached);
  return v == Vendor::authInit || v == Vendor::authChallenge;
}

// Vendor 0x28 {length 1, value 0|1}: keyboard cover sleep (0) or wake (1) report
// (adapted from slwyts/Project-SunUEFI 0747 patch). Returns 0 (asleep), 1 (awake), or -1.
inline int vendorSleepState(const Report &r)
{
  if (r.id != 0x22 && r.id != 0x23 && r.id != 0x24 && r.id != 0x26) return -1;
  if (r.length < 12 || r.bytes[2] != 0x38 || r.bytes[3] != 0x80) return -1;
  if (r.bytes[4] == 0x28 && r.bytes[5] == 1 && r.bytes[6] <= 1) return int(r.bytes[6]);
  return -1;
}

// piano-keyboard-auth=1: the answer to an authentication message, as the Linux driver gives it with its helper open. A request
// (0x24, any value) gets the init; the cover's init reply (0x31, its UID at +8: at least 24 bytes) gets the offline s3t1; the
// cover's challenge (0x32, 16 bytes at +22: at least 38) would need the helper's token, which is not sent.
enum class AuthStep : uint8_t { none, init, s3t1, challenge, tooShort };
inline AuthStep authReply(const Report &r, uint8_t wire[kCommandWire])
{
  int attached;
  switch (vendorKind(r, &attached)) {
  case Vendor::authRequest: authInit(wire); return AuthStep::init;
  case Vendor::authInit:
    if (r.length < 24) return AuthStep::tooShort;
    authS3t1(wire);
    return AuthStep::s3t1;
  case Vendor::authChallenge: return r.length < 38 ? AuthStep::tooShort : AuthStep::challenge;
  default: return AuthStep::none;
  }
}

// ---------------------------------------------------------------------------------------------------------- the keyboard report
// What goes to macOS for each controller keyboard report {5, modifiers, 0, six usages}: the same 9 bytes, except
//   - a report with ErrorRollOver (or POST Fail / Undefined: usages 1..3) in a key slot keeps the keys last sent, with the new
//     modifiers: the controller has more keys down than it can list, and the previous set is the best known state (Linux's HID core
//     ignores such an array the same way; macOS would see every held key released and pressed again);
//   - with fnRow: Right Ctrl (modifier bit 4) held makes 1..0, -, = (usages 0x1e..0x27, 0x2d, 0x2e) into F1..F12 (0x3a..0x45). A key
//     so made stays an F key until it is released, whatever Ctrl does meanwhile, and Right Ctrl is not reported while any is held
//     (no stray digit, no stuck F key, no Ctrl+F chord).
constexpr uint8_t kModLeftCtrl = 1u << 0, kModRightCtrl = 1u << 4;
class Keys {
 public:
  bool fnRow = false;
  // Returns true on rollover, when the input key slots cannot be used to detect new presses.
  bool filter(const uint8_t *in, uint8_t out[kKeyboardBytes])
  {
    for (unsigned i = 0; i < kKeyboardBytes; ++i) out[i] = in[i];
    bool rollover = false;
    for (unsigned i = 3; i < kKeyboardBytes; ++i) rollover = rollover || (in[i] >= 1 && in[i] <= 3);
    if (rollover) {
      ++rollovers_;
      for (unsigned i = 0; i < 6; ++i) out[3 + i] = sent_[i];
    } else if (fnRow) {
      uint16_t down = 0;
      for (unsigned i = 3; i < kKeyboardBytes; ++i) {
        const int slot = rowSlot(in[i]);
        if (slot < 0) continue;
        const uint16_t bit = uint16_t(1u << slot);
        down |= bit;
        if ((in[1] & kModRightCtrl) || (fn_ & bit)) {
          fn_ |= bit;
          out[i] = uint8_t(0x3a + slot);
        }
      }
      fn_ &= down;
    }
    if (fn_) out[1] &= uint8_t(~kModRightCtrl);
    for (unsigned i = 0; i < 6; ++i) sent_[i] = out[3 + i];
    mods_ = out[1];
    return rollover;
  }
  // A shortcut, Left Control + usage, on top of what is held: Control down, the key down, the key up, Control up (four reports,
  // so the system sees the modifier before the key). Returns 4.
  unsigned shortcut(uint8_t usage, uint8_t out[4][kKeyboardBytes]) const
  {
    for (unsigned r = 0; r < 4; ++r) {
      out[r][0] = kIdKeyboard;
      out[r][1] = r < 3 ? uint8_t(mods_ | kModLeftCtrl) : mods_;
      out[r][2] = 0;
      for (unsigned i = 0; i < 6; ++i) out[r][3 + i] = sent_[i];
    }
    unsigned slot = 5;
    for (unsigned i = 0; i < 6; ++i)
      if (!sent_[i]) { slot = i; break; }
    out[1][3 + slot] = usage;
    return 4;
  }
  // Whether a report puts a key down that was not down before (a modifier alone does not count), for the typing guard.
  static bool newKey(const uint8_t *before, const uint8_t *now)
  {
    for (unsigned i = 3; i < kKeyboardBytes; ++i) {
      if (now[i] <= 3) continue;
      bool held = false;
      for (unsigned j = 3; j < kKeyboardBytes && !held; ++j) held = before[j] == now[i];
      if (!held) return true;
    }
    return false;
  }
  void reset() { for (uint8_t &k : sent_) k = 0; fn_ = 0; mods_ = 0; }
  const uint8_t *sent() const { return sent_; }
  uint32_t rollovers() const { return rollovers_; }
  uint16_t fnHeld() const { return fn_; }

 private:
  static int rowSlot(uint8_t usage)
  {
    if (usage >= 0x1e && usage <= 0x27) return usage - 0x1e;   // 1..9, 0
    if (usage == 0x2d) return 10;                              // -
    if (usage == 0x2e) return 11;                              // =
    return -1;
  }
  uint8_t sent_[6] = {}, mods_ = 0;
  uint16_t fn_ = 0;
  uint32_t rollovers_ = 0;
};

// ----------------------------------------------------------------------------------------------- the multitouch route
// The cover trackpad's Apple-multitouch publication (piano-keyboard-mt=1, the default; =0 the byte-identical plain wheel
// + Control+arrow fallback). The virtual USB child uses the removable TopCase 613
// profile. Ordinary scrolling remains available until the host reads the surface
// or enables the stream. A native client can interpret the following contacts:
//   - only counted contacts (Wn8030Piano.h Pointer: palms, the resting thumb and a typing-ignored touch are out before
//     this sees them, so the 250 ms disable-while-typing guard gates the MT frames too - the plugin does no
//     disable-while-typing for an external trackpad);
//   - two or more counted fingers claim the frame: every counted finger is tracked start -> touching, a missing one is
//     lifted once and left out, and when fewer than two remain the gesture ends (the end sequence: everything tracked
//     lifts, gone 10 ms later with the type undefined, empty 20 ms later - TouchMt's mtEnd); a finger still counted
//     afterwards moves nothing until every finger is up (no cursor jump);
//   - only the physical left switch sets the header bit. macOS interprets taps on claimed touches.
//   - one finger plus taps and presses of a touch that was never claimed stay the plain pointer: no double cursor move.
// The coordinate map (Part 2 of COVER-TRACKPAD-APPLE-MT-REA.md): the pad is X 0..3199 over 94 mm, Y 0..2135 over 42 mm;
// the MT frame is fixed X -4067..4067, Y -2603..2603 with y UP (the pad's y points down), so per axis, centred, clamped:
//   xUnit = (x - 1599) * 8134 / 3199  and  yUnit = (1067 - y) * 5206 / 2135;
// the surface answers (9400 x 4200, 0.01 mm) are what the plugin converts the units back with.
constexpr uint32_t kMtCoverLocationId = 0x504b4d00;                              // 'PKM' (the touchscreen's MT is 'PTM')
constexpr uint32_t kMtCoverSurfaceWidth = 9400, kMtCoverSurfaceHeight = 4200;    // 0.01 mm
constexpr unsigned kCoverMtFrames = 3;   // lift, gone, empty
// kFingers is the slot count of one 0x19 report. A hybrid scan may contain lifts and palms as well as tips.
constexpr unsigned kScanRecords = 8, kMtContacts = 5;
constexpr unsigned kMtFrameFingers = 2 * kMtContacts;
static_assert(kMtFrameFingers <= wn8030::kMtMaxFingers);   // a full turnover: lifts before starts

struct CoverMtFrame {
  wn8030::MtFinger f[kMtFrameFingers] = {};
  unsigned n = 0;
  uint8_t button = 0;   // the header's left-press bit (mtFrame carries bit 0 only)
  uint32_t dtMs = 0;    // after the frame that triggered it (the end sequence's later frames)

  bool boostsInput() const { return button || activeTips(); }

  unsigned activeTips() const
  {
    unsigned active = 0;
    for (unsigned i = 0; i < n; ++i)
      if (f[i].state == wn8030::kMtStateStart || f[i].state == wn8030::kMtStateTouching) ++active;
    return active;
  }
};
struct CoverMtOut {
  bool claimed = false;   // the frame is the multitouch path's: the plain pointer engine emits nothing
  CoverMtFrame frames[kCoverMtFrames];
  unsigned frameCount = 0;
};

constexpr int32_t mtCoverX(int32_t x)
{
  const int64_t v = (int64_t(x) - int64_t(kTouchXMax) / 2) * (wn8030::kMtMaxX - wn8030::kMtMinX) / int64_t(kTouchXMax);
  return v < wn8030::kMtMinX ? wn8030::kMtMinX : v > wn8030::kMtMaxX ? wn8030::kMtMaxX : int32_t(v);
}
constexpr int32_t mtCoverY(int32_t y)   // the pad's y points down, the MT surface's up
{
  const int64_t v = (int64_t(kTouchYMax) / 2 - int64_t(y)) * (wn8030::kMtMaxY - wn8030::kMtMinY) / int64_t(kTouchYMax);
  return v < wn8030::kMtMinY ? wn8030::kMtMinY : v > wn8030::kMtMaxY ? wn8030::kMtMaxY : int32_t(v);
}

constexpr wn8030::MtSurface kMtCoverSurface{kMtCoverSurfaceWidth, kMtCoverSurfaceHeight,
                                    mtCoverX(0), mtCoverY(kTouchYMax), mtCoverX(kTouchXMax), mtCoverY(0)};

// One multitouch tracker (Pointer owns one, gated by PointerConfig::mt). Integer only, no allocation, no I/O:
// tests/cover_mt_host.cpp runs it with the frame encoding on the host.
class CoverMt {
 public:
  bool active() const { return mode_ != Mode::idle; }
  void cancel(bool down, CoverMtOut *o)
  {
    release(o);
    if (down) mode_ = Mode::inert;
    o->claimed = true;
  }
  unsigned gestures() const { return gestures_; }
  unsigned frames() const { return framesSent_; }

  // This frame's counted contacts (ids with their pad positions, desktop orientation), the left-press bit and the
  // typing verdict: what to send into `o`. A touch the typing guard ignored claims nothing.
  void update(const uint8_t *ids, const int32_t *xs, const int32_t *ys, unsigned fingers, bool press, bool ignored, CoverMtOut *o)
  {
    o->claimed = false;
    o->frameCount = 0;
    switch (mode_) {
    case Mode::idle:
      if (ignored || fingers < 2) return;
      count_ = 0;
      ++gestures_;
      mode_ = Mode::multi;
      refresh(ids, xs, ys, fingers);
      emit(o, press);
      o->claimed = true;
      return;
    case Mode::multi: {
      wn8030::MtFinger before[kMtContacts];
      const unsigned beforeN = count_;
      for (unsigned i = 0; i < count_; ++i) before[i] = tracked_[i];
      refresh(ids, xs, ys, fingers);
      if (count_ >= 2) {
        emit(o, press);
        o->claimed = true;
        return;
      }
      // Fewer than two left: the gesture ends. The end covers what was tracked before this frame's refresh (TouchMt's
      // mtEnd lifts the still-down finger too); finalize() sends the sequence in this same touch().
      pendingN_ = beforeN;
      for (unsigned i = 0; i < beforeN; ++i) pending_[i] = before[i];
      count_ = 0;
      mode_ = Mode::pending;
      o->claimed = true;
      return;
    }
    case Mode::pending:   // finalize() resolves it within the same touch(); a stray one just stays held
    case Mode::inert:
      o->claimed = true;
      if (mode_ == Mode::inert && !fingers) mode_ = Mode::idle;   // the hold ends when every finger is up
      return;
    }
  }

  // End the gesture with the switch clear. Hold any remaining finger until all fingers are up.
  void finalize(bool anyDown, CoverMtOut *o)
  {
    if (mode_ != Mode::pending) return;
    unsigned at = o->frameCount;
    if (at < kCoverMtFrames) {
      CoverMtFrame &fr = o->frames[at++];
      for (unsigned i = 0; i < pendingN_; ++i) {
        wn8030::MtFinger f = pending_[i];
        lifted(f);
        fr.f[fr.n++] = f;
      }
      ++framesSent_;
    }
    if (at < kCoverMtFrames) {
      CoverMtFrame &fr = o->frames[at++];
      fr.dtMs = 10;
      for (unsigned i = 0; i < pendingN_; ++i) {
        wn8030::MtFinger f = pending_[i];
        lifted(f);
        f.state = wn8030::kMtStateGone;
        f.type = wn8030::kMtTypeUndefined;
        fr.f[fr.n++] = f;
      }
      ++framesSent_;
    }
    if (at < kCoverMtFrames) o->frames[at++].dtMs = 20;   // empty: no fingers, the gesture is over
    o->frameCount = at;
    o->claimed = true;
    mode_ = anyDown ? Mode::inert : Mode::idle;
    pendingN_ = 0;
  }

  // A detach or a blank: everything tracked lifts, gone, empty; nothing is claimed.
  void release(CoverMtOut *o)
  {
    o->claimed = false;
    o->frameCount = 0;
    const wn8030::MtFinger *set = mode_ == Mode::pending ? pending_ : tracked_;
    const unsigned n = mode_ == Mode::pending ? pendingN_ : count_;
    const bool had = mode_ == Mode::multi || mode_ == Mode::pending;
    mode_ = Mode::idle;
    count_ = pendingN_ = 0;
    if (!had || !n) return;
    unsigned at = 0;
    {
      CoverMtFrame &fr = o->frames[at++];
      for (unsigned i = 0; i < n; ++i) {
        wn8030::MtFinger f = set[i];
        lifted(f);
        fr.f[fr.n++] = f;
      }
    }
    {
      CoverMtFrame &fr = o->frames[at++];
      fr.dtMs = 10;
      for (unsigned i = 0; i < n; ++i) {
        wn8030::MtFinger f = set[i];
        lifted(f);
        f.state = wn8030::kMtStateGone;
        f.type = wn8030::kMtTypeUndefined;
        fr.f[fr.n++] = f;
      }
    }
    o->frames[at++].dtMs = 20;   // empty
    o->frameCount = at;
    framesSent_ += 3;
  }

 private:
  enum class Mode : uint8_t { idle, multi, pending, inert };

  static void lifted(wn8030::MtFinger &f)
  {
    f.state = wn8030::kMtStateLift;
    f.major = f.minor = f.size = f.pressure = 0;
  }
  // This frame's counted contacts against the tracked ones: the missing ones kept (their last state, for emit's lift,
  // which heads the frame), the rest touching at their new place, new ones started (the lowest finger number and the
  // first finger type not in use, as TouchMt assigns).
  void refresh(const uint8_t *ids, const int32_t *xs, const int32_t *ys, unsigned fingers)
  {
    bool missing[kMtContacts] = {};
    liftedN_ = 0;
    for (unsigned i = 0; i < count_; ++i) {
      bool present = false;
      for (unsigned j = 0; j < fingers; ++j) present = present || ids[j] == trackedIds_[i];
      if (!present) lifted_[liftedN_++] = tracked_[i];
      missing[i] = !present;
    }
    wn8030::MtFinger next[kMtContacts];
    uint8_t nextIds[kMtContacts] = {};
    unsigned nn = 0;
    for (unsigned j = 0; j < fingers && nn < kMtContacts; ++j) {
      int at = -1;
      for (unsigned i = 0; i < count_; ++i)
        if (!missing[i] && trackedIds_[i] == ids[j]) { at = int(i); break; }
      if (at >= 0) {
        next[nn] = tracked_[at];
        next[nn].state = wn8030::kMtStateTouching;
      } else {
        next[nn] = newFinger(next, nn);
      }
      next[nn].x = mtCoverX(xs[j]);
      next[nn].y = mtCoverY(ys[j]);
      nextIds[nn] = ids[j];
      ++nn;
    }
    count_ = nn;
    for (unsigned i = 0; i < nn; ++i) {
      trackedIds_[i] = nextIds[i];
      tracked_[i] = next[i];
    }
  }
  wn8030::MtFinger newFinger(const wn8030::MtFinger *sent, unsigned sentN) const
  {
    wn8030::MtFinger f = {};
    for (uint8_t s = 1; s <= 15; ++s) {
      bool used = false;
      for (unsigned i = 0; i < count_; ++i) used = used || tracked_[i].id == s;
      for (unsigned i = 0; i < sentN; ++i) used = used || sent[i].id == s;
      if (!used) { f.id = s; break; }
    }
    static const uint8_t kTypes[5] = {wn8030::kMtTypeIndex, wn8030::kMtTypeMiddle, wn8030::kMtTypeRing,
                                      wn8030::kMtTypeLittle, wn8030::kMtTypeThumb};
    f.type = wn8030::kMtTypeUndefined;
    for (uint8_t t : kTypes) {
      bool used = false;
      for (unsigned i = 0; i < count_; ++i) used = used || tracked_[i].type == t;
      for (unsigned i = 0; i < sentN; ++i) used = used || sent[i].type == t;
      if (!used) { f.type = t; break; }
    }
    f.state = wn8030::kMtStateStart;
    f.major = wn8030::kMtMajor;
    f.minor = wn8030::kMtMinor;
    f.size = wn8030::kMtSize;
    f.pressure = wn8030::kMtPressure;
    return f;
  }
  // One frame: the tracked ones missing from this frame's list lifted first, then the tracked ones (start or touching).
  // Every record fits: kMtContacts lifts + kMtContacts starts is what kMtFrameFingers reserves, so a replaced finger's
  // start is never dropped off its first frame (it would surface as touching without a start).
  void emit(CoverMtOut *o, bool press)
  {
    if (o->frameCount >= kCoverMtFrames) return;
    CoverMtFrame &fr = o->frames[o->frameCount++];
    fr.button = press ? 1 : 0;
    for (unsigned i = 0; i < liftedN_ && fr.n < kMtFrameFingers; ++i) {
      wn8030::MtFinger f = lifted_[i];
      lifted(f);
      fr.f[fr.n++] = f;
    }
    for (unsigned i = 0; i < count_ && fr.n < kMtFrameFingers; ++i) fr.f[fr.n++] = tracked_[i];
    ++framesSent_;
  }

  Mode mode_ = Mode::idle;
  uint8_t trackedIds_[kMtContacts] = {};
  wn8030::MtFinger tracked_[kMtContacts] = {}, pending_[kMtContacts] = {}, lifted_[kMtContacts] = {};
  unsigned count_ = 0, pendingN_ = 0, liftedN_ = 0;
  unsigned gestures_ = 0, framesSent_ = 0;
};

// ------------------------------------------------------------------------------------------------------- the pointer for macOS
// macOS's HID event driver makes no pointer events of a touchpad's finger collections (UniXNU-sheng KeyboardCover.cpp: only Apple's
// own trackpads have a driver), so the touchpad becomes a relative mouse (HidDescriptors.h makeTouchpadDescriptor, 7 bytes, no
// report ID): {buttons (bit 0 left, 1 right, 2 middle), X LE16, Y LE16, wheel, AC pan}. macOS then accelerates it as a mouse of the
// declared resolution (HIDPointerResolution) and scrolls by the declared scroll resolution. Design from UniXNU-sheng Wn8030.c
// wn8030_pointer_report (one finger moves, two scroll, no jump when fingers change, palms lifted), for piano's 8-byte fingers, with:
//   - contacts: the first `contact count` (byte 26) records, as Linux's hid-multitouch reads this Windows-8 digitizer (a
//     contact not reported is lifted); MT joins zero-count continuations, the plain route uses the primary packet only;
//     until the touchpad has sent a non-zero count the tip flags alone decide. A touching contact without confidence is a palm.
//   - scale: Y counts are scaled by 2/3 into X counts (the touchpad's HID descriptor: X 0..3199 over 94 mm, Y 0..2135 over 42 mm),
//     so a millimetre is the same on both axes; X counts per pointer count `divide` (1: 865 counts per inch of finger travel).
//   - scrolling: two fingers (three without gestures), one wheel / AC Pan count per `scrollCounts` X counts (5: ~0.15 mm, ten per
//     former line step), the direction of macOS's "natural" setting like a Mac trackpad (with natural on, the default, content
//     follows the fingers: fingers up = wheel up), `scrollInvert` flips both axes. The axis locks once 1.2 mm of travel shows one
//     dominant (twice the other), as Mac trackpads scroll straight; a diagonal start stays free. No inertia.
//   - the press (button 1): the left button, or the right one when it starts with two fingers down (kept until the press ends);
//     the second button is the right one; for `pressSettleMs` after the press changes plain pointer motion stops (a clickpad's press
//     moves the contact). Two fingers more than `secondaryMm` apart press the left button (a finger resting elsewhere, not a
//     two-finger click).
//   - a resting thumb (`restingThumb`, 2026-11-12): a contact in the pad's bottom fifth (Y past `kRestY`, the edge nearest the
//     user) while another contact is above it is excluded unless the same pair has moved vertically together. A still
//     thumb neither makes a press a right click, nor turns one
//     finger's motion into scrolling, nor moves the fingers' mean. In attend4 9 of 31 presses had two fingers down, all without
//     motion and several with one at Y 1800-1914: right clicks where left clicks were meant.
//   - taps (`tap`): within `tapMs` (220) and `tapTravel` (150 X counts, ~4.4 mm), without a press or scroll. The budget
//     covers the centroid path and each finger's path. One finger clicks left, two right, three middle.
//     The `tapVeto` hook (PianoTouchClient.h) drops taps during a screen touch. All three cover taps in attend1 (33-56 ms)
//     came inside a screen tap, 11-16 ms before the screen's own click (two clicks for one).
//   - typing (`typingMs`): a touch that starts within that time after a key went down is ignored (no motion, scroll, tap or
//     gesture; the press still works), as libinput's disable-while-typing.
//   - gestures (`gestures`): three fingers moving 9 mm, mostly along one axis, once per three-finger touch: up = Mission Control,
//     down = App Exposé, left = the Space to the right, right = the Space to the left (a Mac trackpad's three-finger swipes; the
//     kext sends Control + arrow through the keyboard device). Off: three fingers scroll; the swipe is still recognised for the log.
//   - multitouch (`mt`, piano-keyboard-mt=1): two or more counted fingers are the multitouch device's (CoverMt below): momentum
//     scrolling, pinch, rotate, secondary click and three-finger swipes from macOS's own stack. While a touch is claimed the plain
//     engine is silent through the last lift, including any remaining finger after the MT end sequence. A held plain
//     button is released once on claim, then the frames carry the physical press. mt=0 keeps all gestures on the plain path.
constexpr unsigned kPointerBytes = 7;
constexpr int32_t kYNum = 2, kYDen = 3;
constexpr int32_t kRestY = int32_t(kTouchYMax) * 4 / 5;   // the bottom fifth (after invertY): where a resting thumb lies
struct PointerConfig {
  int32_t divide = 1;          // touchpad X counts per pointer count
  int32_t scrollCounts = 5;    // X counts of finger travel per wheel / AC Pan count
  bool tap = true;
  bool invertX = false, invertY = false, scrollInvert = false, axisLock = true, gestures = false;
  bool mt = false;             // piano-keyboard-mt: two or more counted fingers are the multitouch device's (CoverMt below)
  bool restingThumb = true;    // exclude a resting thumb from the bottom fifth
  uint32_t typingMs = 250, pressSettleMs = 50;
  uint32_t tapMs = 220;        // a tap: at most this long ...
  uint32_t tapTravel = 150;    // ... and this much travel (X counts)
  uint32_t secondaryMm = 45;   // two fingers pressing farther apart than this: the left button
  // Asked before a tap is sent (the tap's duration in ms); true drops it. The kext's: a finger on the touch screen meanwhile.
  bool (*tapVeto)(void *context, uint32_t tapMs) = nullptr;
  void *tapVetoContext = nullptr;
};
enum class Swipe : uint8_t { none, up, down, left, right };
inline const char *swipeName(Swipe s)
{
  switch (s) {
  case Swipe::none: return "none";
  case Swipe::up: return "up (Mission Control, Control+Up)";
  case Swipe::down: return "down (App Expose, Control+Down)";
  case Swipe::left: return "left (the Space to the right, Control+Right)";
  case Swipe::right: return "right (the Space to the left, Control+Left)";
  }
  return "?";
}
// The keyboard usage (with Left Control) a swipe sends.
inline uint8_t swipeUsage(Swipe s)
{
  switch (s) {
  case Swipe::up: return 0x52;      // Up Arrow
  case Swipe::down: return 0x51;    // Down Arrow
  case Swipe::left: return 0x4f;    // Right Arrow: the next Space
  case Swipe::right: return 0x50;   // Left Arrow
  default: return 0;
  }
}
// One touch from the first finger down to the last one up, for the log.
struct Gesture {
  uint32_t ms, travel, moves, scrolls;   // duration, longest finger or centroid path in X counts, motion and scroll reports
  int32_t x0, y0, x1, y1;                // where it started and ended (touchpad counts; the fingers' mean)
  uint8_t most, tap;                     // most fingers at once; the tap's button (1 left, 2 right, 4 middle; 0 none)
  bool pressed, typing;                  // the pad was pressed; ignored as typing
  uint8_t pressButton;                   // the press's button (1 left, 2 right; 0 no press)
  bool vetoed, rested;                   // a tap dropped by tapVeto; a resting thumb was left out

  Swipe swipe;                           // a three-finger swipe recognised (sent only with gestures on)
};
class Pointer {
 public:
  explicit Pointer(const PointerConfig &c = PointerConfig()) : cfg_(c) {}
  void configure(const PointerConfig &c) { cfg_ = c; }
  // The multitouch route (piano-keyboard-mt): the detach/blank end sequence for whatever is still tracked, and its counters.
  void mtRelease(CoverMtOut *o) { mt_.release(o); }
  unsigned mtFrames() const { return mt_.frames(); }
  unsigned mtGestures() const { return mt_.gestures(); }
  // A key went down (not a modifier alone): touches starting within typingMs are ignored.
  void keyTyped(uint64_t ms) { lastKeyMs_ = ms; typed_ = true; }
  // A touchpad report: up to two pointer reports (a tap: press, then release) into out; returns how many. A recognised
  // three-finger swipe (gestures on) is left for takeSwipe(). With `mt` (and mt on in the config) the multitouch path's
  // frames of this frame are put there: a claimed frame (two or more counted fingers, until the end sequence is done)
  // emits nothing on the plain pointer device.
  unsigned touch(const uint8_t *tp, uint64_t ms, uint8_t out[2][kPointerBytes], CoverMtOut *mt = nullptr,
                 uint32_t session = 0)
  {
    CoverMtOut mo;
    lostTouch_ = false;
    const bool claimedBefore = mt_.active();   // the claim as the previous frame left it (a finishing touch's verdict)
    const bool native = cfg_.mt && mt && session && ((!fingers_ && !claimedBefore) || mtSession_ == session);
    const unsigned count = tp[26];
    // A new primary may replace a lost continuation. It cannot restore a lost receiver.
    const bool streamEnded = scan_.total && (scan_.lost || !mt || session != scan_.session);
    const uint8_t *records = tp + 2;
    uint8_t switchBits = tp[1];
    unsigned slots = count ? (count < kFingers ? count : kFingers) : (countSeen_ ? 0 : kFingers);
    if (count) {
      // The tap deadline can fall between this primary and its continuation.
      if (count >= 2 || (switchBits & 3)) tapDue_ = 0;
      if (scan_.total) tapDisqualified_ = true;   // a new primary supersedes an incomplete scan
      scan_.total = 0;
      countSeen_ = true;
      // A cancelled claim still needs every slot to tell when its last finger lifts.
      const bool assemble = native || claimedBefore || streamEnded;
      continuation_ = count > kFingers && !assemble;
      if (count > kFingers && assemble) {
        mo.claimed = claimedBefore;
        if (mt) *mt = mo;
        if (count > kScanRecords) { tapDisqualified_ = true; return 0; }
        scan_.session = session;
        scan_.lost = !native || streamEnded;
        scan_.buttons = switchBits;
        scan_.total = count;
        scan_.received = 0;
        scan_.append(records);
        return 0;
      }
    } else if (scan_.total) {
      ++continuations_;
      scan_.lost = streamEnded;
      // There is no scan serial. A missing continuation followed by all-up must not resurrect the primary.
      bool empty = !switchBits;
      for (unsigned i = 0; i < 8 * kFingers; ++i) empty = empty && !records[i];
      // While draining a cancelled gesture, an empty last slot cannot release tips in the primary.
      if (empty && !streamEnded) {
        tapDisqualified_ = true;
        switchBits = 0;
      } else {
        scan_.append(records);
        if (scan_.received < scan_.total) {
          mo.claimed = claimedBefore;
          if (mt) *mt = mo;
          return 0;
        }
        records = scan_.records;
        slots = scan_.total;
        switchBits = scan_.buttons;
      }
      scan_.total = 0;
    } else if (continuation_) {
      continuation_ = false;
      ++continuations_;
      if (mt) *mt = mo;
      return 0;
    }
    // The touching contacts (lifted ones and palms out), in desktop orientation (invertX / invertY first).
    unsigned seen = 0;
    uint8_t ids[kMtContacts] = {};
    int32_t xs[kMtContacts] = {}, ys[kMtContacts] = {};
    bool palmFollowed = false;
    unsigned lifted = 0;
    for (unsigned f = 0; f < slots; ++f) {
      const uint8_t *p = records + 8 * f;
      if ((p[0] & 1) == 0) {
        // With no count, an empty slot is padding, even when its ID matches.
        if (count || slots > kFingers || (p[0] & 4))
          for (unsigned i = 0; i < fingers_; ++i)
            if (contacts_[i].id == p[1]) lifted |= 1u << i;
        continue;
      }
      if ((p[0] & 4) == 0) {   // a palm: if it was a finger, its disappearance cannot finish a tap
        for (unsigned i = 0; i < fingers_; ++i) palmFollowed = palmFollowed || contacts_[i].id == p[1];
        continue;
      }
      if (seen == kMtContacts) continue;
      bool duplicate = false;
      for (unsigned i = 0; i < seen; ++i) duplicate = duplicate || ids[i] == p[1];
      if (duplicate) continue;
      ids[seen] = p[1];
      xs[seen] = cfg_.invertX ? int32_t(kTouchXMax) - int32_t(le16(p + 4)) : int32_t(le16(p + 4));
      ys[seen] = cfg_.invertY ? int32_t(kTouchYMax) - int32_t(le16(p + 6)) : int32_t(le16(p + 6));
      ++seen;
    }
    // Classify coordinated motion before filtering. A stroke can enter the thumb strip mid-gesture.
    const unsigned moving = cfg_.restingThumb ? movingTips(ids, xs, ys, seen, switchBits & 3, native) : 0;
    bool above = false;
    for (unsigned f = 0; f < seen; ++f) above = above || ys[f] < kRestY;
    uint8_t resting[kMtContacts];
    Contact next[kMtContacts];
    unsigned fingers = 0, restCount = 0, continued = 0;
    bool restoredThumb = false;
    int32_t x = 0, y = 0, fx[2] = {}, fy[2] = {}, mtx[kMtContacts] = {}, mty[kMtContacts] = {};
    for (unsigned f = 0; f < seen; ++f) {
      const uint8_t id = ids[f];
      if (cfg_.restingThumb && !(moving & (1u << f)) && above && ys[f] >= kRestY) {
        resting[restCount++] = id;
        continue;
      }
      ids[fingers] = id;
      // A pinch can move both fingers while their mean stays still. Follow IDs across slot changes.
      next[fingers] = {id, xs[f], ys[f], 0};
      for (unsigned i = 0; i < fingers_; ++i) {
        const Contact &prev = contacts_[i];
        if (prev.id != id) continue;
        const int32_t dx = xs[f] - prev.x, dy = ys[f] - prev.y;
        next[fingers].travel = prev.travel + scaledDistance(dx, dy);
        ++continued;
        break;
      }
      for (unsigned i = 0; i < restCount_; ++i) restoredThumb = restoredThumb || restingIds_[i] == id;
      if (fingers < 2) { fx[fingers] = xs[f]; fy[fingers] = ys[f]; }
      mtx[fingers] = xs[f]; mty[fingers] = ys[f];   // the MT path's copy (CoverMt::update)
      x += xs[f];
      y += ys[f];
      ++fingers;
    }
    if (fingers) { x /= int32_t(fingers); y /= int32_t(fingers); }
    const bool replaced = continued < fingers && continued < fingers_;
    uint8_t tapButton = 0;
    // A new set starts its own gesture. An explicit lift can also finish the outgoing tap.
    if (fingers && !continued) {
      if (touching_ && !palmFollowed && lifted == (1u << fingers_) - 1) {
        tapButton = finishTouch(ms, switchBits & 3);
      }
      touching_ = true;
      downMs_ = ms;
      maxFingerTravel_ = centroidTravel_ = 0;
      most_ = 0;
      pressed_ = pressing_ || second_;
      tapDisqualified_ = restoredThumb;
      swipeDone_ = false;
      ignored_ = cfg_.typingMs && typed_ && elapsedMs(ms, lastKeyMs_) < cfg_.typingMs;
      claimedTouch_ = false;
      g_ = Gesture();
      g_.x0 = x;
      g_.y0 = y;
      g_.pressButton = pressing_ ? pressButton_ : 0;
      g_.typing = ignored_;
    } else if (palmFollowed || replaced || (moving && restoredThumb)) {
      tapDisqualified_ = true;
    }
    // The multitouch route (piano-keyboard-mt=1) at the counted-contact stage: palms, the resting thumb and a
    // typing-ignored touch never reach it, so the 250 ms guard gates the MT frames too. A claim (two or more counted
    // fingers, through the end sequence) silences the plain engine below: the wheel, the Control+arrow swipes and the
    // buttons included - the frames carry the left-press bit, and the plugin scrolls, swipes and secondary-clicks.
    // Choose a route on the first contact. A late probe cannot steal a wheel gesture.
    if (!claimedBefore && !fingers_ && fingers) mtSession_ = cfg_.mt && mt ? session : 0;
    if (!mt || session != mtSession_ || streamEnded) mtSession_ = 0;
    if (mtSession_) {
      mt_.update(ids, mtx, mty, fingers, (switchBits & 1) != 0, ignored_, &mo);
    } else if (claimedBefore || streamEnded) {
      // A full scan can contain only lifts. Suppress only fingers still down, releasing any plain button below.
      mt_.cancel(fingers != 0, &mo);
      tapButton = 0;
      tapDisqualified_ = true;
    }
    frameClaim_ = mo.claimed;
    if (frameClaim_) claimedTouch_ = true;
    if (fingers) { g_.x1 = x; g_.y1 = y; }
    if (fingers > most_) most_ = uint8_t(fingers);
    if (restCount && touching_) g_.rested = true;
    if (switchBits & 3) pressed_ = true;
    // The press (button 1): which button it is is decided when it starts; motion settles after each change. Two fingers far
    // apart (millimetres: 34 X counts, 51 Y counts each) are one finger pressing and one resting.
    const bool press = switchBits & 1;
    if (press && !pressing_) {
      const int32_t dx = fx[1] - fx[0], dy = (fy[1] - fy[0]) * kYNum / kYDen;
      const int64_t far = int64_t(cfg_.secondaryMm) * 34;
      const bool apart = fingers == 2 && int64_t(dx) * dx + int64_t(dy) * dy > far * far;
      pressButton_ = fingers >= 2 && !apart ? 2 : 1;
      if (touching_) g_.pressButton = pressButton_;
    }
    if (press != pressing_ || bool(switchBits & 2) != second_) settleUntil_ = ms + cfg_.pressSettleMs;
    pressing_ = press;
    second_ = switchBits & 2;
    uint8_t buttons = press ? pressButton_ : 0;
    if (switchBits & 2) buttons |= 2;
    const bool threeSwipe = fingers >= 3;
    // Rebase when membership changes. Slot reordering alone preserves motion.
    if (fingers != fingers_ || replaced) {
      moveX_ = moveY_ = scrollX_ = scrollY_ = 0;
      lockX_ = lockY_ = 0;
      lock_ = 0;
      swipeX0_ = x;
      swipeY0_ = y;
    } else if (fingers) {
      const int32_t dx = x - x_, dy = y - y_;
      // Keep the continuous motion on both sides of a handoff, excluding the shift when fingers change.
      centroidTravel_ += scaledDistance(dx, dy);
      // A newly claimed pair has already sent motion to the host during plain pointer settling.
      if (!ignored_ && (ms >= settleUntil_ || (frameClaim_ && fingers == 2))) {
        if (threeSwipe) swipe(x, y);   // recognised either way; with gestures on three fingers do nothing else
        if (threeSwipe && cfg_.gestures) {
        } else if (fingers == 1) {
          if (!frameClaim_) {   // claimed: a remaining finger after a gesture moves nothing until every finger is up
            moveX_ += dx;
            moveY_ += kYNum * dy;
          }
        } else {
          lock(dx, dy);
          if (frameClaim_) {
            // The plugin scrolls. Keep the plain wheel silent.
            if (lock_) tapDisqualified_ = true;
          } else {
            const int32_t sign = cfg_.scrollInvert ? -1 : 1;
            scrollX_ += sign * dx;
            scrollY_ -= sign * kYNum * dy;
          }
        }
      }
    }
    if (!fingers && touching_) {
      tapButton = finishTouch(ms, buttons != 0);
    }
    fingers_ = uint8_t(fingers);
    for (unsigned f = 0; f < fingers; ++f) {
      contacts_[f] = next[f];
      if (next[f].travel > maxFingerTravel_) maxFingerTravel_ = next[f].travel;
    }
    restCount_ = uint8_t(restCount);
    for (unsigned f = 0; f < restCount; ++f) restingIds_[f] = resting[f];
    x_ = x;
    y_ = y;
    // Until the scroll axis is decided nothing scrolls; then only the locked axis (a free one: both).
    if (lock_ == 1) scrollX_ = 0;
    if (lock_ == 2) scrollY_ = 0;
    unsigned n = 0;
    const int32_t mx = take(&moveX_, cfg_.divide, 32767), my = take(&moveY_, kYDen * cfg_.divide, 32767);
    const bool scrolling = !cfg_.axisLock || lock_;
    const int32_t sy = scrolling ? take(&scrollY_, kYDen * cfg_.scrollCounts, 127) : 0;
    const int32_t sx = scrolling ? take(&scrollX_, cfg_.scrollCounts, 127) : 0;
    // The claim silences the plain engine - its buttons included. A button the plain device holds when the claim
    // starts would strand (the report that releases it is suppressed while buttons_ still advances): hand it over,
    // one plain release (buttons 0, no motion), and the plain device holds nothing for the whole claim.
    const bool claimRelease = frameClaim_ && buttons_ != 0;
    const bool emit = !frameClaim_ && (mx || my || sy || sx || buttons != buttons_);
    buttons_ = frameClaim_ ? 0 : buttons;   // claimed: the plain mouse holds nothing, the frames carry the press
    if (emit) {
      put(out[n++], buttons, mx, my, sy, sx);
      if (mx || my) {
        // Do not commit during a staggered landing or click later at the moved cursor.
        tapDue_ = 0;
        ++g_.moves;
      }
      if (sx || sy) ++g_.scrolls;
    } else if (claimRelease) {
      put(out[n++], 0, 0, 0, 0, 0);   // the plain mouse lets go as the multitouch frames take the press
    }
    mt_.finalize(fingers != 0, &mo);
    // #295: a short lift can precede the first two-tip frame by 47–68 ms.
    // A replacement can even finish the old tap on the very frame that claims it.
    if (frameClaim_ || buttons || pendingSession_ != mtSession_) tapDue_ = 0;
    if (frameClaim_ && tapButton) tapButton = finished_.tap = 0;
    if (tapButton == 1 && mtSession_) {
      // A second completed tap commits the first if still pending.
      tapButton = tapDue_ ? 1 : 0;
      pendingSession_ = mtSession_;
      tapDue_ = ms + 80;   // lower end of the reporter's proposed 80–120 ms window
    }
    if (tapButton) n = emitTap(tapButton, out);
    if (mt) *mt = mo;
    return n;
  }
  // Run after draining input so a queued claim wins over the deadline.
  uint64_t tapDeadlineMs() const { return tapDue_; }
  unsigned flushTap(uint64_t ms, uint32_t session, uint8_t out[2][kPointerBytes])
  {
    if (session != pendingSession_) tapDue_ = 0;
    if (!tapDue_ || ms < tapDue_) return 0;
    tapDue_ = 0;
    return emitTap(1, out);
  }
  // The touch that just ended (once per touch), for the log.
  bool takeGesture(Gesture *g)
  {
    if (!gestureDone_) return false;
    gestureDone_ = false;
    *g = finished_;
    return true;
  }
  // A three-finger swipe to send (gestures on), once.
  Swipe takeSwipe()
  {
    const Swipe s = pendingSwipe_;
    pendingSwipe_ = Swipe::none;
    return s;
  }
  // The MCU's own relative mouse report (ID 2): buttons, X, Y, wheel.
  static void mouse(const uint8_t *m, uint8_t out[kPointerBytes])
  {
    const int32_t wheel = int16_t(le16(m + 6));
    put(out, m[1] & 7, int16_t(le16(m + 2)), int16_t(le16(m + 4)), wheel > 127 ? 127 : wheel < -127 ? -127 : wheel, 0);
  }
  static void release(uint8_t out[kPointerBytes]) { put(out, 0, 0, 0, 0, 0); }
  // Called after dispatch, including any complete prefix. A fresh touch cancels
  // suspicion even on a damaged frame. Silence alone never ends a static hold.
  bool recoverAfterFrame(Frame frame, bool truncatedTouch)
  {
    if (truncatedTouch) lostTouch_ = fingers_ || buttons_ || mt_.active() || scan_.total;
    return frame == Frame::reports && lostTouch_;
  }
  // A detach: nothing held, nothing pending; the counters stay (the MT tracker's restart, the kext counts its own).
  void reset(bool preserveTyping = false)
  {
    const bool typed = typed_;
    const uint64_t lastKey = lastKeyMs_;
    const uint32_t taps = taps_, gestures = gestures_, continuations = continuations_, swipes = swipes_, vetoes = vetoes_;
    const bool countSeen = countSeen_;
    *this = Pointer(cfg_);
    if (preserveTyping) {
      typed_ = typed;
      lastKeyMs_ = lastKey;
    }
    vetoes_ = vetoes;
    taps_ = taps;
    gestures_ = gestures;
    continuations_ = continuations;
    swipes_ = swipes;
    countSeen_ = countSeen;
  }
  uint32_t taps() const { return taps_; }
  uint32_t vetoes() const { return vetoes_; }
  uint32_t gestures() const { return gestures_; }
  uint32_t continuations() const { return continuations_; }
  uint32_t swipes() const { return swipes_; }

 private:
  bool lostTouch_ = false;
  struct SplitScan {
    uint32_t session = 0;
    unsigned received = 0, total = 0;
    bool lost = false;
    uint8_t buttons = 0, records[8 * kScanRecords] = {};
    void append(const uint8_t *p)
    {
      for (unsigned i = 0; i < kFingers && received < total; ++i, ++received)
        for (unsigned j = 0; j < 8; ++j) records[8 * received + j] = p[8 * i + j];
    }
  } scan_;

  // Two tips must move vertically together as before. For native swipes a low tip must move along the
  // same axis as another tip. Only matching IDs can establish that evidence, even if the slot order changes.
  unsigned movingTips(const uint8_t *ids, const int32_t *xs, const int32_t *ys, unsigned n, bool pressed, bool native)
  {
    if (n < 2 || (n > 2 && !native)) {
      previousN_ = 0;
      return 0;
    }
    unsigned matched = 0, moving = 0;
    unsigned direction[4] = {};
    for (unsigned i = 0; i < n; ++i) {
      const unsigned bit = 1u << i;
      for (unsigned j = 0; j < previousN_; ++j) {
        const Tip &p = previous_[j];
        if (ids[i] != p.id) continue;
        ++matched;
        if (p.moving) moving |= bit;
        if (ys[i] != p.y) direction[ys[i] > p.y] |= bit;
        if (n > 2 && xs[i] != p.x) direction[2 + (xs[i] > p.x)] |= bit;
        break;
      }
    }
    // Pauses and reversals keep the decision only within the same group. A new pair starts fresh.
    if (matched != n || n != previousN_) moving = 0;
    if (!pressed && (n > 2 || previousN_ == 2))
      for (unsigned mask : direction)
        if (mask & (mask - 1)) moving |= mask;
    for (unsigned i = 0; i < n; ++i) previous_[i] = {ids[i], xs[i], ys[i], bool(moving & (1u << i))};
    previousN_ = n;
    return moving;
  }

  static uint32_t scaledDistance(int32_t dx, int32_t dy)
  {
    return kYDen * (dx < 0 ? -dx : dx) + kYNum * (dy < 0 ? -dy : dy);
  }
  unsigned emitTap(uint8_t button, uint8_t out[2][kPointerBytes])
  {
    ++taps_;
    put(out[0], button, 0, 0, 0, 0);
    release(out[1]);
    return 2;
  }

  uint8_t finishTouch(uint64_t ms, bool buttonsDown)
  {
    const uint64_t duration = elapsedMs(ms, downMs_);
    const uint32_t travel = maxFingerTravel_ > centroidTravel_ ? maxFingerTravel_ : centroidTravel_;
    g_.travel = (uint64_t(travel) + kYDen / 2) / kYDen;
    // A staggered lift can end the MT frames before the touch ends. Ownership lasts through both lifts.
    bool tapped = !claimedTouch_ && most_ <= 3 && cfg_.tap && !buttonsDown && !pressed_ && !ignored_ && !tapDisqualified_ &&
                  !g_.scrolls && ms >= downMs_ && duration <= cfg_.tapMs && g_.travel <= cfg_.tapTravel;
    if (tapped && cfg_.tapVeto && cfg_.tapVeto(cfg_.tapVetoContext, uint32_t(duration))) {
      tapped = false;
      g_.vetoed = true;
      ++vetoes_;
    }
    touching_ = false;
    swipeDone_ = false;
    g_.ms = uint32_t(duration);
    g_.most = most_;
    g_.pressed = pressed_;
    g_.tap = tapped ? (most_ >= 3 ? 4 : most_ == 2 ? 2 : 1) : 0;
    finished_ = g_;
    ++gestures_;
    gestureDone_ = true;
    return g_.tap;
  }

  // Three fingers: 300 X counts (~9 mm) from where three were first down, along an axis at least twice the other.
  void swipe(int32_t x, int32_t y)
  {
    if (swipeDone_) return;
    const int32_t dx = x - swipeX0_, dy = (y - swipeY0_) * kYNum / kYDen;
    const int32_t ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    Swipe s = Swipe::none;
    if (ay >= 300 && ay >= 2 * ax) s = dy < 0 ? Swipe::up : Swipe::down;
    else if (ax >= 300 && ax >= 2 * ay) s = dx < 0 ? Swipe::left : Swipe::right;
    if (s == Swipe::none) return;
    swipeDone_ = true;
    g_.swipe = s;
    ++swipes_;
    if (cfg_.gestures && !frameClaim_) pendingSwipe_ = s;   // claimed: the plugin's three-finger swipe is the native one
  }
  // The scroll axis: decided after 40 X counts (~1.2 mm) of travel; 1 vertical, 2 horizontal, 3 free.
  void lock(int32_t dx, int32_t dy)
  {
    if (!cfg_.axisLock || lock_) return;
    // Keep the common denominator across reports. Three moves of 20 Y count as 40 X.
    lockX_ += kYDen * (dx < 0 ? -dx : dx);
    lockY_ += kYNum * (dy < 0 ? -dy : dy);
    if (lockX_ + lockY_ < 40 * kYDen) return;
    lock_ = lockY_ >= 2 * lockX_ ? 1 : lockX_ >= 2 * lockY_ ? 2 : 3;
  }
  static int32_t take(int32_t *pending, int32_t unit, int32_t limit)
  {
    int32_t steps = *pending / unit;
    if (steps > limit) steps = limit;
    if (steps < -limit) steps = -limit;
    *pending -= steps * unit;
    return steps;
  }
  static void put(uint8_t *o, uint8_t buttons, int32_t x, int32_t y, int32_t wheel, int32_t pan)
  {
    o[0] = buttons;
    putLe16(o + 1, uint16_t(int16_t(x)));
    putLe16(o + 3, uint16_t(int16_t(y)));
    o[5] = uint8_t(int8_t(wheel));
    o[6] = uint8_t(int8_t(pan));
  }
  PointerConfig cfg_;
  CoverMt mt_;
  uint32_t mtSession_ = 0, pendingSession_ = 0;
  uint64_t tapDue_ = 0;
  struct Contact {
    uint8_t id;
    int32_t x, y;
    uint32_t travel;   // cumulative distance in 1/kYDen X counts
  };
  Contact contacts_[kMtContacts] = {};
  struct Tip { uint8_t id; int32_t x, y; bool moving; };
  Tip previous_[kMtContacts] = {};
  unsigned previousN_ = 0;
  uint8_t restingIds_[kMtContacts] = {}, restCount_ = 0;
  uint8_t fingers_ = 0, buttons_ = 0, most_ = 0, pressButton_ = 1, lock_ = 0;
  bool touching_ = false, pressed_ = false, pressing_ = false, second_ = false, continuation_ = false, countSeen_ = false;
  bool gestureDone_ = false, ignored_ = false, typed_ = false, swipeDone_ = false, tapDisqualified_ = false;
  bool frameClaim_ = false, claimedTouch_ = false;   // this frame's MT claim; the touch has been claimed at all
  int32_t x_ = 0, y_ = 0, moveX_ = 0, moveY_ = 0, scrollX_ = 0, scrollY_ = 0, swipeX0_ = 0, swipeY0_ = 0;
  uint32_t maxFingerTravel_ = 0, centroidTravel_ = 0, lockX_ = 0, lockY_ = 0;
  uint64_t downMs_ = 0, lastKeyMs_ = 0, settleUntil_ = 0;
  uint32_t taps_ = 0, gestures_ = 0, continuations_ = 0, swipes_ = 0, vetoes_ = 0;
  Swipe pendingSwipe_ = Swipe::none;
  Gesture g_ = {}, finished_ = {};
};

// ------------------------------------------------------------------------------------------------- the cover's backlight
// The keyboard backlight (command 0x23, 0..100; Linux's nanosic::kbd_backlight): the level set at boot (piano-keyboard-backlight,
// default 50), the keyboard-brightness keys (consumer 0x79 up, 0x7a down, 0x7c toggle, 10 per step) and the idle timeout
// (default 30 s without a key or touch). Each event returns the value to send, or -1 for nothing. Only successful writes
// count as shown, including the backlight command in the attach sequence.
class Backlight {
 public:
  void configure(uint32_t level, uint32_t idleMs)
  {
    level_ = level;
    idleMs_ = idleMs;
    detach();
  }
  int attach(uint64_t ms)
  {
    lastInputMs_ = ms;
    // Replay after power-on without discarding a write confirmed during the frame drain.
    return request(level_, true);
  }
  int input(uint64_t ms)
  {
    lastInputMs_ = ms;
    return request(level_);   // back from idle, or a previous write failed
  }
  int tick(uint64_t ms)
  {
    if (!idleMs_ || shown_ < 0 || elapsedMs(ms, lastInputMs_) < idleMs_) return -1;
    return request(0);
  }
  int consumer(uint16_t usage, uint64_t ms)
  {
    lastInputMs_ = ms;
    uint32_t level = level_ > 100 ? 0 : level_;
    if (usage == 0x79) level = level + 10 > 100 ? 100 : level + 10;
    else if (usage == 0x7a) level = level < 10 ? 0 : level - 10;
    else if (usage == 0x7c) { if (level) { toggled_ = level; level = 0; } else level = toggled_ ? toggled_ : 50; }
    else return -1;
    level_ = level;
    return request(level_);
  }
  void noteSent(uint8_t value)
  {
    shown_ = value;
    attemptsLeft_ = 0;
  }
  void detach() { shown_ = target_ = -1; }
  uint32_t level() const { return level_; }

 private:
  int request(uint32_t value, bool replay = false)
  {
    if (value > 100) return -1;
    if (replay || target_ != int(value)) {
      target_ = int(value);
      // One write and one retry on the next event. Persistent NACKs must not cost a write per poll or touch.
      attemptsLeft_ = replay || target_ != shown_ ? 2 : 0;
    }
    if (!attemptsLeft_) return -1;
    --attemptsLeft_;
    return target_;
  }
  uint32_t level_ = 0, idleMs_ = 0, toggled_ = 0;
  int shown_ = -1, target_ = -1;
  unsigned attemptsLeft_ = 0;
  uint64_t lastInputMs_ = 0;
};

// ------------------------------------------------------------------------------------------------------------ the poll plan
// The serving loop has no interrupt: it sleeps, then looks at gpio97's latched rising edge (TLMM keeps it while the loop sleeps,
// so a sleep only delays a frame, never loses it). How long it sleeps (battery): `activeMs` (piano-keyboard-poll, 4) while reports
// flow, i.e. for `holdMs` (2 s) after the last frame with reports or edge; `idleMs` (piano-keyboard-idle-poll, 30: the first
// keystroke after a pause waits at most that) while the cover is attached and open; `slowMs` (piano-keyboard-slow-poll, 200) while
// it is detached or the hall sensor says closed. The read the loop makes without an edge (insurance against a lost one) follows the
// mode too: every 1, 5 or 10 s. The hall sensor is sampled every `hallMs` (500). Wakeups are counted per minute for the log.
// With piano-keyboard-irq=1 and the TLMM summary interrupt live (package/common/PianoIrq.h) the loop waits for the edge itself:
// waitMs() below.
// How an interrupt wait ended: woken with the edge latched (the interrupt), woken by an LED request (a kick), timed out with the
// edge latched (a miss: the interrupt did not come), or none of these (a plain timeout, or the line went away).
enum class WaitEnd : uint8_t { timeout, irq, kick, miss };
inline WaitEnd waitEnd(bool woke, bool edge, bool kicked)
{
  if (woke && edge) return WaitEnd::irq;
  if (woke && kicked) return WaitEnd::kick;
  if (!woke && edge) return WaitEnd::miss;
  return WaitEnd::timeout;
}

enum class PollMode : uint8_t { active, idle, slow };
inline const char *pollModeName(PollMode m) { return m == PollMode::active ? "active" : m == PollMode::idle ? "idle" : "slow"; }
struct PollConfig {
  uint32_t activeMs = 4, idleMs = 30, slowMs = 200, holdMs = 2000, hallMs = 500;
};
class PollPlan {
 public:
  struct Minute {
    uint32_t wakes, inMode[3], ms;
  };
  void configure(const PollConfig &c) { cfg_ = c; }
  const PollConfig &config() const { return cfg_; }
  // The wake and the frame drain share a read baseline. An older sample cannot shorten the active interval.
  uint64_t activity(uint64_t now)
  {
    if (now > last_) last_ = now;
    seen_ = true;
    return last_;
  }
  PollMode mode(uint64_t now, bool attached, bool closed) const
  {
    if (seen_ && elapsedMs(now, last_) < cfg_.holdMs) return PollMode::active;
    return !attached || closed ? PollMode::slow : PollMode::idle;
  }
  uint32_t sleepMs(PollMode m) const { return m == PollMode::active ? cfg_.activeMs : m == PollMode::idle ? cfg_.idleMs : cfg_.slowMs; }
  uint32_t readEveryMs(PollMode m) const { return m == PollMode::active ? 1000 : m == PollMode::idle ? 5000 : 10000; }
  // From xifan-xifan/PianoKeyboard (pins/keyboard.lock.toml). Shorten both
  // the insurance read interval and the timeout while the data pin stays high.
  uint32_t readIntervalMs(PollMode m, bool quiet) const { return quiet ? sleepMs(m) : readEveryMs(m); }
  // How long the loop waits for gpio97 (docs/power-irq.md §6). Polled: the mode's sleep. With the interrupt live the wait ends
  // early on the edge, so its timeout only bounds the bookkeeping: the read-every interval, at most the hall sensor's period
  // (500 ms), in every mode; a burst (a frame with reports just read) never waits; after 50 read errors in a row 1 s.
  // With the hall sensor on its own shared TLMM summary slot (hallIrqLive), waits need not wake every hallMs to poll it.
  uint32_t waitMs(PollMode m, bool irqLive, bool burst, bool erroring, bool quiet = false, bool hallIrqLive = false) const
  {
    if (burst) return 0;
    if (erroring) return 1000;
    if (!irqLive) return sleepMs(m);
    const uint32_t every = readIntervalMs(m, quiet);
    if (hallIrqLive) return every;
    return every < cfg_.hallMs ? every : cfg_.hallMs;
  }
  // One wakeup of the loop in mode m. Every 60 s (from the first wakeup) a minute's summary is ready for takeMinute().
  void wake(uint64_t now, PollMode m)
  {
    if (!started_) {
      started_ = true;
      windowStart_ = now;
    }
    ++wakes_;
    ++inMode_[unsigned(m)];
    const uint64_t elapsed = elapsedMs(now, windowStart_);
    if (elapsed >= 60000) {
      minute_ = {wakes_, {inMode_[0], inMode_[1], inMode_[2]}, uint32_t(elapsed)};
      ready_ = true;
      windowStart_ = now;
      wakes_ = 0;
      inMode_[0] = inMode_[1] = inMode_[2] = 0;
    }
  }
  bool takeMinute(Minute *m)
  {
    if (!ready_) return false;
    ready_ = false;
    *m = minute_;
    return true;
  }

 private:
  PollConfig cfg_;
  uint64_t last_ = 0, windowStart_ = 0;
  bool seen_ = false, ready_ = false, started_ = false;
  uint32_t wakes_ = 0, inMode_[3] = {};
  Minute minute_ = {};
};

}  // namespace pianokeyboard
#endif
