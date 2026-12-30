// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/breezeczz/UniXNU-caihong commit 53670d214535f8a69907c4aef3f140197b7024f6
// (package/PadBluetoothHciShim.inc).
// Copyright (c) 2026 breezeczz and yzddmr6.
//
// Kernel H4 compatibility shim between stock unmodified macOS 27.3 BlueTool / bluetoothd
// (transport-encoding = 3, POSIX UART /dev/cu.BLTH) and the Qualcomm WCN7860 controller:
//   - Complete H4 TX frame reassembly up to 2064 bytes so partial client writes on close
//     never reach WCN7860, full-MTU A2DP L2CAP/ACL frames stay intact, and unknown H4
//     indicators or oversized frames are drained and dropped without losing frame sync.
//   - Local Command Complete replies for Broadcom/Apple/SRS vendor commands (OGF 0x3f:
//     0xfc79/0xfc5a identify BCM4388C2 0xb8, 0xfdd0 sub (0x01, 0x17) returns 0x79b8 (matching BCM4388C2 0xb8 / SRS_7932)
//     while echoing 2-byte sub-opcodes for other 0xfdd0 VSCs so bluetoothd's _SRS_SubOpcodeChecker
//     completes immediately instead of timing out, 0xfc01/0xfc1a acknowledge BD_ADDR, 0xfc1c/0xfc1e/0xfc7e/0xfd02
//     acknowledge Broadcom SCO/PCM/WBS setup so HFP proceeds to standard HCI SCO, 0xfe29 and 0xfdd0 sub 0x04
//     translate to standard LE scan commands, remaining
//     0xfc00..0xffff return Unknown HCI Command 0x01) and Default Erroneous Data Reporting
//     (0x0c5a -> 0x00 disabled, 0x0c5b -> 0x00 success).
//   - Standard HCI sanitization: strips random Own_Address_Type bit 0 when no random address
//     has been programmed yet (Bluetooth Core Spec Vol 4 Part E 7.8.10/7.8.53/7.8.64; Linux
//     include/net/bluetooth/hci.h), clamps LE_Set_Scan_Enable booleans, and normalizes
//     Enhanced_Setup/Accept_Synchronous_Connection (0x043d/0x043e) Input/Output_Data_Path to
//     0x00 (HCI-over-UART) while preserving CVSD/mSBC coding formats. Legacy Setup/Accept
//     commands are translated to enhanced commands for WCN7860.
//   - Continuous H4 RX stream framer across client sessions: sets Read_Local_Supported_Commands
//     (0x1002) byte 18 bits 2..3 (Linux net/bluetooth/hci_sync.c commands[18] & 0x0c) for
//     0x0c5a/0x0c5b, learns Read_Buffer_Size (0x1005) SCO MTU and LE_Read_Local_Supported_Features
//     (0x2003) capability bits, filters unsupported LE_Set_Event_Mask (0x2001) bits such as BT 5.4
//     PAwR bit 40, tracks active LE handles to normalize LE ACL TX PB=0b10 -> 0b00, and completes
//     passive BLE 5.0 0x3e/0x07 & 0x3e/0x0c link-ready events after 0x3e/0x04.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "HciH4.h"

namespace sm8750bt {

struct PianoBtHciShim {
  static constexpr size_t kTxBufBytes = 2064;
  static constexpr size_t kRxBufBytes = 1024;
  // H4 wire frame bound: 1-byte H4 indicator + 4-byte ACL/ISO header + 2064-byte payload (1 + H4Decoder::kMax).
  static constexpr size_t kMaxRxFrameBytes = 5u + kTxBufBytes;
  static constexpr size_t kMaxLeHandles = 32;
  // macOS 27.3 bluetoothd Broadcom/SRS vendor parser accepts 0xb8 (BCM_4388C2) in 0xfc79/0xfc5a/0xfdd0 replies.
  static constexpr uint8_t kBcm4388C2ChipId = 0xb8;

  uint8_t txBuf[kTxBufBytes] = {};
  size_t txHave = 0;
  size_t txNeed = 0;
  size_t txDiscard = 0;
  bool txReady = false;
  // One HCI command credit, held in its original form until it is safe to
  // translate. The H4 command header has one octet of parameter length.
  uint8_t heldCommand[4 + 255] = {};
  size_t heldLen = 0;

  uint8_t rxBuf[kRxBufBytes] = {};
  size_t rxHead = 0;
  size_t rxLen = 0;
  // At most one translation can finish while the regular RX ring is full.
  uint8_t deferredReply[9] = {};  // longest CC includes the two SRS sub-opcodes
  size_t deferredReplyLen = 0;

  struct RxFramer {
    uint8_t hdr[14] = {};   // through SCO packet count in Read Buffer Size CC
    uint8_t leMeta[16] = {};
    size_t pos = 0;
    size_t total = 0;
    uint8_t legacySco = 0;   // outstanding translated Setup (bit 0) and Accept (bit 1)
    bool patchCmdMask = false;
    bool watchBufSize = false;
    bool watchLeFeat = false;
    bool watchLeMeta = false;
    bool stopAfterFrame = false;
  } rxFramer;

  bool sawLeMaskThisFrame = false;
  // The controller owns the bytes. Only a confirmed address can select random Own_Address_Type.
  bool hasRandomAddress = false;  // Pending or confirmed across client close.
  bool confirmedRandomAddress = false;
  size_t pendingRandomAddresses = 0;
  bool hasLeFeatures = false;
  uint8_t leFeatures[8] = {};
  uint8_t scoMtu = 0;
  uint16_t scoCapacity = 0;

  // UART worker only. WCN7860 stalled after four unanswered writes (mccding #32).
  // Prime at most one frame and keep up to three on the host. Each
  // complete RX packet permits one more write, never bank ticks across silence.
  struct Voice {
    static constexpr unsigned depth = 3;
    static constexpr uint64_t lifetimeUs = 40000;  // mccding commit 886b670e5f, ScoStats::kStartupWaitUs
    struct Packet {
      uint64_t expires;
      uint8_t data[4 + 255];  // H4 indicator, handle, one-byte length, payload
    } packets[depth];
    unsigned head = 0, count = 0;
    uint16_t handle = 0;
    bool active = false, cvsd = false, ready = false;
    bool predatesLink = false;

    void clear()
    {
      count = head = 0;
      active = cvsd = ready = predatesLink = false;
    }
    void pop()
    {
      head = (head + 1) % depth;
      --count;
    }
    void enqueue(const uint8_t *frame, uint64_t now)
    {
      if (count == depth) pop();  // Prefer current audio to delayed speech.
      auto &packet = packets[(head + count++) % depth];
      packet.expires = now + lifetimeUs;
      for (unsigned i = 0; i < 4u + frame[3]; ++i) packet.data[i] = frame[i];
    }
  } voices[3]{};  // Bound storage even if a controller reports excess links.
  bool sawVoiceLink = false;

  Voice *findVoice(uint16_t handle)
  {
    for (auto &v : voices)
      if (v.active && v.handle == handle) return &v;
    return nullptr;
  }

  void closeVoice(uint16_t handle)
  {
    if (auto *v = findVoice(handle)) v->clear();
    // Keep H4 aligned by draining only the old payload still on the tty.
    if (txHave >= 4 && txBuf[0] == 3 && le16(txBuf + 1) == handle) {
      txDiscard = txNeed - txHave;
      txHave = txNeed = 0;
      txReady = false;
    }
  }

  void connectVoice(uint16_t handle, bool cvsd)
  {
    closeVoice(handle);
    sawVoiceLink = true;
    for (auto &v : voices) {
      if (v.active) continue;
      v.handle = handle;
      v.active = true;
      v.cvsd = cvsd;
      v.ready = cvsd && scoCapacity > 1;
      // For a split header the handle may still be unknown. Reject this
      // frame only if it resolves to a link created after it started.
      v.predatesLink = txHave && txBuf[0] == 3;
      return;
    }
  }

  static bool cvsdRate(const uint8_t *p)
  {
    return le16(p) == 8000 && !le16(p + 2) && le16(p + 4) == 8000 && !le16(p + 6);
  }


  static constexpr uint16_t kNoHandle = 0xffffu;
  // Bound classic ACL tracking like the LE table. An untracked peer defaults to narrowband.
  struct ClassicAcl {
    uint16_t handle = kNoHandle;
    uint8_t address[6] = {};   // BD_ADDR in HCI wire order
    bool wideBand = false;

    bool matches(const uint8_t *peer) const
    {
      if (handle == kNoHandle) return false;
      for (size_t i = 0; i < sizeof(address); ++i)
        if (address[i] != peer[i]) return false;
      return true;
    }
  };
  ClassicAcl classicAcls[kMaxLeHandles] = {};

  // WCN7860 BTFW.GANGES.2.0.0-00343 HCI_LE_Read_Number_of_Supported_Advertising_Sets (0x203b) reports <= 16 sets.
  static constexpr size_t kMaxAdvSets = 16;
  uint64_t advSetRandomMask = 0;
  uint8_t advSetRandAddr[kMaxAdvSets][6] = {};
  uint16_t advSetCreatedMask = 0;
  uint16_t advSetRandCachedMask = 0;
  uint16_t advSetRandAppliedMask = 0;
  // Bounded 1:1 in-flight command FIFOs sized to kMaxAdvSets (16) so every advertising set can pipeline one command.
  static constexpr size_t kPendingAdvQueueCap = kMaxAdvSets;
  struct PendingSetRand {
    uint8_t handle = 0xffu;
    uint8_t addr[6] = {};
  };
  PendingSetRand pendingSetRandQ[kPendingAdvQueueCap] = {};
  uint8_t pendingSetRandHead = 0;
  uint8_t pendingSetRandCount = 0;
  uint8_t pendingRemoveQ[kPendingAdvQueueCap] = {};
  uint8_t pendingRemoveHead = 0;
  uint8_t pendingRemoveCount = 0;
  enum class AdvRandTrans : uint8_t { Idle = 0, WaitParams, WaitSetRand };
  AdvRandTrans advRandTrans = AdvRandTrans::Idle;
  bool advRandNeedReplay = false;
  uint16_t advRandOp = 0;
  uint8_t advRandHandle = 0;
  uint8_t replyHold[8] = {};
  size_t replyHoldLen = 0;
  uint8_t advRandReply[8] = {};
  uint8_t replyFlush[8] = {};
  size_t replyFlushPos = 0;
  size_t replyFlushLen = 0;
  uint64_t advRandReplayed = 0;
  uint16_t leHandles[kMaxLeHandles] = {};
  uint8_t leHandleReadySeen[kMaxLeHandles] = {};
  uint8_t leHandleCount = 0;
  uint64_t leMaskCount = 0;
  uint64_t leMaskPatched = 0;
  uint64_t lastLeMaskFrom = 0;
  uint64_t lastLeMaskTo = 0;
  uint64_t vscCount = 0;
  uint64_t leAclPbFixed = 0;
  uint64_t leReadySynth = 0;

  // Sequenced translation for SRS _SRS_LESetScanEnable (0xfdd0 sub 0x04 0x01) into standard
  // BT 5.0 Extended Scan commands (0x2041 + 0x2042) so WCN7860 never sees legacy scan commands
  // after Extended Advertising is active and respects Num_HCI_Command_Packets == 1.
  enum class ScanTrans : uint8_t { Idle = 0, WaitDisable, WaitParams, WaitFinalEnable };
  ScanTrans scanTrans = ScanTrans::Idle;
  bool leScanActive = false;
  bool scanHeld = false;  // complete command in txBuf behind a direct scan enable

  static bool scanEnable(uint16_t op) { return op == 0x200cu || op == 0x2042u; }

  // Bluetooth Core Vol 4 Part E 7.8.10-11 and 7.8.64-65.
  template <class Log>
  static void logScanRefusal(const uint8_t *ev, size_t len, Log log)
  {
    CommandComplete cc;
    CommandStatus cs;
    const bool complete = parseCommandComplete(ev, len, cc) && cc.retLen == 1;
    if (!complete && !parseCommandStatus(ev, len, cs)) return;
    const uint16_t op = complete ? cc.opcode : cs.opcode;
    const uint8_t status = complete ? cc.ret[0] : cs.status;
    if (status && (scanEnable(op) || op == 0x200bu || op == 0x2041u)) log(op, status);
  }
  uint16_t scanReplyOpcode = 0xfdd0u;
  uint8_t scanReplySub2 = 0x01u;
  uint8_t scanTargetEnable = 0;
  uint8_t scanTargetFilterDup = 0;
  uint8_t scanParamsCmd[12] = {};
  uint8_t synthTxBuf[16] = {};
  size_t synthTxLen = 0;
  uint64_t scanTranslated = 0;

  // Discards client-scoped TX partial state and queued synthetic replies on /dev/cu.BLTH close
  // while keeping rxFramer synchronized with the controller's continuous UART byte stream.
  void resetSession()
  {
    // The controller keeps running across close. Keep the undecided CC/CS
    // prefix and all confirmed sends, even when the address FIFO is discarded.
    if (translationSent()) fenceReply();
    for (auto &d : directCommands) d.orphaned = d.pending != 0;
    orphanResetCount += activeResetCount;
    activeResetCount = 0;
    if (!resetPending() && fencedOpcode() && !recoveryFailed()) recovery = Recovery::WaitLate;
    for (size_t i = replyFlushPos; i < replyFlushLen; ++i) (void)filterRxByte(rxFramer, replyFlush[i], this);
    if (!fencedOpcode() && !orphanResetCount) {
      for (size_t i = 0; i < replyHoldLen; ++i) (void)filterRxByte(rxFramer, replyHold[i]);
      replyHoldLen = 0;
    }
    for (auto &v : voices) v.clear();
    rxFramer.legacySco = 0;
    txHave = 0;
    txNeed = 0;
    txDiscard = 0;
    txReady = false;
    heldLen = 0;
    scanHeld = false;
    rxHead = 0;
    rxLen = deferredReplyLen = 0;
    scanTrans = ScanTrans::Idle;
    synthTxLen = 0;
    advRandTrans = AdvRandTrans::Idle;
    advRandNeedReplay = false;
    replyFlushPos = 0;
    replyFlushLen = 0;
    pendingSetRandHead = 0;
    pendingSetRandCount = 0;
    pendingRemoveHead = 0;
    pendingRemoveCount = 0;
  }

  // Outgoing Reset must preserve undecided and undelivered RX prefixes.
  void resetControllerState()
  {
    translationReceived = false;
    for (auto &d : directCommands) d = DirectReplies{d.opcode};
    hasRandomAddress = confirmedRandomAddress = false;
    pendingRandomAddresses = 0;
    hasLeFeatures = false;
    for (size_t i = 0; i < sizeof(leFeatures); ++i) leFeatures[i] = 0;
    for (auto &acl : classicAcls) acl = ClassicAcl{};
    for (auto &v : voices) v.clear();
    rxFramer.legacySco = 0;
    scoCapacity = 0;
    scoMtu = 0;
    advSetRandomMask = 0;
    advSetCreatedMask = 0;
    advSetRandCachedMask = 0;
    advSetRandAppliedMask = 0;
    pendingSetRandHead = 0;
    pendingSetRandCount = 0;
    pendingRemoveHead = 0;
    pendingRemoveCount = 0;
    for (size_t h = 0; h < kMaxAdvSets; ++h)
      for (size_t i = 0; i < 6; ++i) advSetRandAddr[h][i] = 0;
    advRandTrans = AdvRandTrans::Idle;
    advRandNeedReplay = false;
    leHandleCount = 0;
    scanTrans = ScanTrans::Idle;
    leScanActive = false;
    synthTxLen = 0;
  }

  void resetController()
  {
    resetSession();
    orphanResetCount = receivedResetCount = 0;
    replyHoldLen = 0;
    replyDeadlineUs = 0;
    staleOpcode = 0;
    recovery = Recovery::None;
    rxFramer = RxFramer{};
    resetControllerState();
  }

  int findLeHandle(uint16_t handle) const
  {
    handle &= 0x0fffu;
    for (uint8_t i = 0; i < leHandleCount; ++i)
      if (leHandles[i] == handle) return int(i);
    return -1;
  }

  void addLeHandle(uint16_t handle)
  {
    handle &= 0x0fffu;
    const int idx = findLeHandle(handle);
    if (idx >= 0) {
      leHandleReadySeen[idx] = 0;
      return;
    }
    if (leHandleCount < kMaxLeHandles) {
      leHandles[leHandleCount] = handle;
      leHandleReadySeen[leHandleCount] = 0;
      ++leHandleCount;
    }
  }

  void markLeReadySeen(uint16_t handle, uint8_t bit)
  {
    const int idx = findLeHandle(handle);
    if (idx >= 0) leHandleReadySeen[idx] |= bit;
  }

  void removeLeHandle(uint16_t handle)
  {
    const int idx = findLeHandle(handle);
    if (idx >= 0) {
      --leHandleCount;
      leHandles[idx] = leHandles[leHandleCount];
      leHandleReadySeen[idx] = leHandleReadySeen[leHandleCount];
    }
  }

  bool isLeHandle(uint16_t handle) const { return findLeHandle(handle) >= 0; }

  // Linux include/net/bluetooth/hci.h HCI_CMD_TIMEOUT (2 * HZ), per physical command.
  static constexpr uint32_t kReplyTimeoutUs = 2000000;
  uint64_t replyDeadlineUs = 0;
  uint16_t staleOpcode = 0;
  bool translationReceived = false;
  enum class Recovery : uint8_t { None, WaitLate, Drained, WaitReset, ResetReceived, Failed };
  Recovery recovery = Recovery::None;
  // Reset replies are FIFO. Only the last send can be a recovery Reset,
  // since it blocks further TX. UART may run ahead of ordered consumption.
  size_t activeResetCount = 0;
  size_t orphanResetCount = 0;
  size_t receivedResetCount = 0;
  size_t pendingResets() const { return orphanResetCount + activeResetCount; }

  // A direct command and a translation can share a physical opcode. Count
  // each confirmed direct send, including pipelined advertising addresses.
  struct DirectReplies {
    uint16_t opcode;
    size_t pending = 0;
    size_t received = 0;  // complete at UART, still pending ordered consumption
    bool orphaned = false;
    bool enable = false;  // requested state for a direct LE scan enable
  };
  // All physical targets of expectedReplyOpcode(). Advertising parameters
  // for handles outside our cache pass through without a translation.
  DirectReplies directCommands[6] = {{0x200c}, {0x2041}, {0x2042}, {0x2035}, {0x2036}, {0x207f}};
  DirectReplies *directReplies(uint16_t opcode)
  {
    for (auto &d : directCommands)
      if (d.opcode == opcode) return &d;
    return nullptr;
  }
  const DirectReplies *pendingScan() const
  {
    for (const auto &d : directCommands)
      if (scanEnable(d.opcode) && d.pending && !d.orphaned) return &d;
    return nullptr;
  }
  bool directPending() const
  {
    for (const auto &d : directCommands)
      if (d.pending) return true;
    return false;
  }
  uint16_t fencedOpcode() const
  {
    if (staleOpcode) return staleOpcode;
    for (const auto &d : directCommands)
      if (d.orphaned) return d.opcode;
    return 0;
  }
  bool resetPending() const { return recovery == Recovery::WaitReset || recovery == Recovery::ResetReceived; }
  // Commit on the final ordered byte, including a short write drained at close.
  void retireReset(bool status, uint8_t error)
  {
    if (!pendingResets()) return;
    const bool recovering = resetPending() && pendingResets() == 1;
    if (status && !error) return;  // Still waiting for the CC.
    if (orphanResetCount) --orphanResetCount;
    else --activeResetCount;
    if (receivedResetCount) --receivedResetCount;
    if (!recovering) return;

    // Core Vol 4 Part E 7.3.2. Only a successful recovery CC synchronizes
    // the controller. Ordinary Resets cleared their state at TX confirmation.
    if (status) recovery = Recovery::Failed;
    else if (error) recovery = fencedOpcode() ? Recovery::WaitLate : Recovery::None;
    else {
      recovery = Recovery::None;
      staleOpcode = 0;
      resetControllerState();
    }
  }
  bool watchingReplies() const
  {
    return translationSent() || staleOpcode || directPending() || pendingResets();
  }

  static bool validCompletion(uint16_t opcode, const uint8_t *ret, size_t len)
  {
    // Advertising parameters return selected TX power after status.
    // Rejected commands can return only the error status.
    if (opcode == 0x2036u || opcode == 0x207fu) return len == 2 || (len == 1 && ret[0]);
    return len == 1;
  }

  // Match in the same order as finishReply. UART receipt stops the timer,
  // but only ordered consumption may update the address FIFO or release TX.
  void observeControllerEvent(const uint8_t *ev, size_t len)
  {
    CommandComplete cc;
    CommandStatus cs;
    uint16_t opcode;
    const bool complete = parseCommandComplete(ev, len, cc) && validCompletion(cc.opcode, cc.ret, cc.retLen);
    if (complete) {
      opcode = cc.opcode;
    } else if (parseCommandStatus(ev, len, cs)) {
      opcode = cs.opcode;  // Reset still requires a CC.
    } else {
      return;
    }

    if (opcode == 0x0c03u && receivedResetCount < pendingResets()) {
      if (!complete && !cs.status) return;
      if (resetPending() && receivedResetCount + 1 == pendingResets()) {
        if (!complete) return;
        recovery = Recovery::ResetReceived;
      }
      ++receivedResetCount;
      return;
    }
    DirectReplies *direct = directReplies(opcode);
    if (direct && direct->received < direct->pending)
      ++direct->received;
    else if ((translationSent() || staleOpcode) && opcode == expectedReplyOpcode())
      translationReceived = true;
  }

  bool translationSent() const { return translating() && !txReady && !synthTxLen; }
  void fenceReply()
  {
    staleOpcode = expectedReplyOpcode();
    recovery = Recovery::WaitLate;
  }

  bool recoveryFailed() const { return recovery == Recovery::Failed; }
  bool awaitingRecovery() const
  {
    if (scanHeld) {
      const auto *d = pendingScan();
      return d && !d->received;
    }
    if (recovery == Recovery::WaitReset) return true;
    if (recovery != Recovery::WaitLate || !heldLen || txReady) return false;
    for (const auto &d : directCommands)
      if (d.orphaned && d.received < d.pending) return true;
    return staleOpcode && !translationReceived;
  }
  uint32_t replyWaitUs(uint64_t now) const
  {
    const bool reply = (translationSent() && !translationReceived) || awaitingRecovery();
    if (reply && now >= replyDeadlineUs) return 1u;
    uint64_t deadline = reply ? replyDeadlineUs : 0;
    for (const auto &v : voices)
      if (v.count && (!deadline || v.packets[v.head].expires < deadline)) deadline = v.packets[v.head].expires;
    if (!deadline) return 0;
    return now < deadline ? uint32_t(deadline - now) : 1u;
  }

  bool expireReply(uint64_t now)
  {
    if (now < replyDeadlineUs) return false;
    if (awaitingRecovery()) {
      // Neither a held retry nor an unanswered Reset can safely reuse the wire.
      recovery = Recovery::Failed;
      return true;
    }
    if (!translationSent() || translationReceived) return false;
    fenceReply();
    // HCI Hardware Failure, with a command credit so the host can recover.
    if (scanTrans != ScanTrans::Idle) {
      completeScanReply(1u, 0x03u);
    } else {
      const uint8_t ev[] = {0x04, 0x0e, 0x04, 1, uint8_t(advRandOp), uint8_t(advRandOp >> 8), 0x03};
      queueReply(ev);
      advRandTrans = AdvRandTrans::Idle;
      advRandNeedReplay = false;
    }
    return true;
  }

  bool translating() const { return scanTrans != ScanTrans::Idle || advRandTrans != AdvRandTrans::Idle; }
  bool txPending() const
  {
    for (const auto &v : voices)
      if (v.count) return true;
    return txReady || txHave || txDiscard || synthTxLen || heldLen || translating();
  }
  bool hostBlocked() const
  {
    return (scanHeld && pendingScan()) || translating() || resetPending() || recoveryFailed() || deferredReplyLen;
  }
  bool hasTxWork(bool hostQueued = false) const
  {
    const bool held = heldLen && !fencedOpcode() && !txHave && !txDiscard;
    bool speech = false;
    for (const auto &v : voices) speech |= v.ready && v.count && !txHave && !txDiscard;
    return txReady || synthTxLen != 0 || ((speech || scanHeld || held || hostQueued) && !hostBlocked());
  }
  bool canDrainRx() const { return rxLen && rxFramer.pos == 0; }
  bool hasDrainableRx() const
  {
    return replyFlushLen != 0 || canDrainRx();
  }
  bool hasReadyWork() const { return hasTxWork() || hasDrainableRx(); }
  size_t rxAvailable() const { return rxLen; }

  static void stripRandomOwnAddr(uint8_t &oat, bool haveRand)
  {
    if (!haveRand && (oat == 0x01u || oat == 0x03u)) oat = uint8_t(oat & ~0x01u);
  }

  ClassicAcl *findClassicAcl(uint16_t handle)
  {
    for (auto &acl : classicAcls)
      if (acl.handle == handle) return &acl;
    return nullptr;
  }

  ClassicAcl *findClassicAcl(const uint8_t *peer)
  {
    for (auto &acl : classicAcls)
      if (acl.matches(peer)) return &acl;
    return nullptr;
  }

  void connectClassicAcl(uint16_t handle, const uint8_t *peer)
  {
    // A new connection starts with WBS off, even when its address or handle is reused.
    if (auto *old = findClassicAcl(peer)) *old = ClassicAcl{};
    auto *acl = findClassicAcl(handle);
    if (!acl) acl = findClassicAcl(kNoHandle);
    if (!acl) return;
    acl->handle = handle;
    for (size_t i = 0; i < sizeof(acl->address); ++i) acl->address[i] = peer[i];
    acl->wideBand = false;
  }

  // bluetoothd of macOS 27.3 has no enhanced synchronous command. It expects a controller that codes the air side
  // itself - CVSD, or mSBC once 0xfdd0 07 04 or 0xfd02 enabled it for the link - and exchanges 16-bit linear PCM over
  // HCI. It sets an mSBC link up with Voice_Setting 0x0063, transparent on the air, which on other links means a codec of
  // the host (AAC-ELD, LC3), and accepts one with air coding 0. A legacy command cannot ask WCN7860 for that: it names
  // neither mSBC nor the data path. Rewrites the one in txBuf, with the values of Linux net/bluetooth/hci_conn.c
  // hci_enhanced_setup_sync; Data_Path 0 is HCI, whose Transport_Unit_Size is 0 (Core Spec Vol 4 Part E 7.1.45, 7.1.46).
  void enhanceScoCmd(uint16_t opcode)
  {
    const bool accept = opcode == 0x0429u;
    const size_t link = accept ? 6u : 2u;   // BD_ADDR or Connection_Handle, before the fields both commands share
    if ((opcode != 0x0428u && !accept) || txBuf[3] != link + 15u) return;
    uint8_t legacy[21];
    for (size_t i = 0; i < link + 15u; ++i) legacy[i] = txBuf[4u + i];
    const uint8_t *f = legacy + link;       // bandwidths (8), Max_Latency (2), Voice_Setting (2), effort, Packet_Type (2)
    const auto *acl = accept ? findClassicAcl(legacy) : findClassicAcl(uint16_t(legacy[0] | (legacy[1] & 0x0fu) << 8));
    const bool wideBand = acl && acl->wideBand;

    struct Coding { uint8_t air, host; uint16_t hostBytesPerSecond; };
    Coding coding;
    switch (f[10] & 0x03u) {                // Air_Coding_Format
    case 0x00u:
      if (wideBand) coding = {0x05u, 0x04u, 32000u};
      else {
        if (le16(f + 10) != 0x0060 || !cvsdRate(f)) return;
        coding = {0x02u, 0x04u, 16000u};
      }
      break;
    case 0x03u:
      if (!accept && wideBand) coding = {0x05u, 0x04u, 32000u};
      else coding = {0x03u, 0x03u, 8000u};
      break;
    default:    return;                     // u-law and A-law air coding: no enhanced equivalent in hci_conn.c
    }

    const size_t plen = link + 57u;
    for (size_t i = 0; i < plen; ++i) txBuf[4u + i] = 0u;
    txBuf[1] = accept ? 0x3eu : 0x3du;
    txBuf[3] = uint8_t(plen);
    for (size_t i = 0; i < link; ++i) txBuf[4u + i] = legacy[i];
    uint8_t *e = txBuf + 4u + link;
    for (size_t i = 0; i < 8u; ++i) e[i] = f[i];
    e[8] = e[13] = coding.air;              // Transmit/Receive_Coding_Format
    e[18] = e[20] = 60u;                    // Transmit/Receive_Codec_Frame_Size
    e[22] = e[26] = uint8_t(coding.hostBytesPerSecond & 0xffu);
    e[23] = e[27] = uint8_t(coding.hostBytesPerSecond >> 8);   // Input/Output_Bandwidth
    e[30] = e[35] = coding.host;            // Input/Output_Coding_Format
    e[40] = e[42] = 16u;                    // Input/Output_Coded_Data_Size
    e[44] = e[45] = 2u;                     // Input/Output_PCM_Data_Format: two's complement
    e[52] = f[8];
    e[53] = f[9];                           // Max_Latency
    e[54] = f[13];
    e[55] = f[14];                          // Packet_Type
    e[56] = f[12];                          // Retransmission_Effort
    rxFramer.legacySco |= accept ? 2u : 1u;
    txHave = txNeed = 4u + plen;
  }

  // The host knows the commands enhanceScoCmd replaced by their own opcodes: their Command Status gets it back. The low
  // byte of the opcode comes first, so it can be changed only once the high one has arrived.
  static bool enhancedScoLow(const RxFramer &f, uint8_t b)
  {
    return f.hdr[0] == 0x04u && f.hdr[1] == 0x0fu && f.total == 7u && f.pos == 5u &&
           ((b == 0x3du && (f.legacySco & 1u)) || (b == 0x3eu && (f.legacySco & 2u)));
  }

  // Linux include/net/bluetooth/hci.h struct hci_cp_enhanced_setup_sync_conn (0x043d, 59 B, base=0)
  // and hci_cp_enhanced_accept_sync_conn (0x043e, 63 B, base=4).
  // Core Vol 4 Part E 7.1.45-46. Preserve the signed PCM representation.
  static void forceHciScoPath(uint8_t *p, size_t base)
  {
    p += base;
    if (!cvsdRate(p + 2) || p[10] != 2 || p[15] != 2) return;
    for (unsigned dir = 0; dir < 2; ++dir) {
      const auto *rate = p + 24 + 4 * dir;
      if (le16(rate) != 16000 || le16(rate + 2) || p[32 + 5 * dir] != 4 ||
          le16(p + 42 + 2 * dir) != 16 || p[46 + dir] != 2 || p[50 + dir] == 0xff) return;
    }
    p[50] = p[51] = 0;  // HCI
    p[52] = p[53] = 0;  // no external transport unit
  }

  // Offsets from Linux piano-v0.12.2 include/net/bluetooth/hci.h:
  //   0x2006 hci_cp_le_set_adv_param.own_address_type (5, len 15)
  //   0x200b hci_cp_le_set_scan_param.own_address_type (5, len 7)
  //   0x200c hci_cp_le_set_scan_enable.{enable,filter_dup} (0..1, len 2)
  //   0x200d hci_cp_le_create_conn.own_address_type (12, len 25)
  //   0x2035 hci_cp_le_set_adv_set_rand_addr.handle (0, len 7)
  //   0x2036 hci_cp_le_set_ext_adv_params.own_addr_type (10, len 25)
  //   0x203c hci_cp_le_remove_adv_set.handle (0, len 1)
  //   0x2041 hci_cp_le_set_ext_scan_params.own_addr_type (0, len >= 3)
  //   0x2043 hci_cp_le_ext_create_conn.own_addr_type (1, len >= 10)
  void completeRandomAddress(uint8_t status)
  {
    --pendingRandomAddresses;
    if (!status) confirmedRandomAddress = true;
    hasRandomAddress = confirmedRandomAddress || pendingRandomAddresses != 0;
  }

  void sanitizeStandardCmd(uint16_t opcode, uint8_t *params, uint8_t plen)
  {
    if (opcode == 0x043du && plen == 59u) {
      forceHciScoPath(params, 0u);
    } else if (opcode == 0x043eu && plen == 63u) {
      forceHciScoPath(params, 4u);
    } else if (opcode == 0x2005u && plen == 6u) {
      ++pendingRandomAddresses;
      hasRandomAddress = true;
    } else if (opcode == 0x2035u && plen == 7u) {
      // Every forwarded 0x2035 (already-created set or out-of-range handle >= kMaxAdvSets)
      // consumes one controller Command Complete / Command Status event; enqueue 1:1 into
      // pendingSetRandQ (using sentinel handle 0xffu when out of range) so pipelined commands
      // stay synchronized without mutating advSetRandomMask before Command Complete.
      const uint8_t h = params[0];
      const bool created = h < kMaxAdvSets && (advSetCreatedMask & uint16_t(1u << h)) != 0u;
      if (pendingSetRandCount < kPendingAdvQueueCap) {
        PendingSetRand &slot = pendingSetRandQ[(pendingSetRandHead + pendingSetRandCount) % kPendingAdvQueueCap];
        slot.handle = created ? h : 0xffu;
        for (size_t i = 0; i < 6u; ++i) slot.addr[i] = params[1u + i];
        ++pendingSetRandCount;
      }
    } else if (opcode == 0x203cu && plen == 1u) {
      if (pendingRemoveCount < kPendingAdvQueueCap) {
        pendingRemoveQ[(pendingRemoveHead + pendingRemoveCount) % kPendingAdvQueueCap] = params[0];
        ++pendingRemoveCount;
      }
    } else if (opcode == 0x203du && plen == 0u) {
      // Masks are cleared upon Command Complete status == 0x00 in RxFramer.
    } else if (opcode == 0x2001u && plen == 8u) {
      uint64_t from = 0;
      for (size_t i = 0; i < 8u; ++i) from |= uint64_t(params[i]) << (8u * i);
      // Clear bit 40 (LE Enhanced Connection Complete [v2], BT 5.4 PAwR) unless 0x2003
      // reported PAwR advertiser/scanner support (leFeatures[5] bits 3..4 = 0x18).
      // On WCN7860 BTFW.GANGES.2.0.0-00343 (leFeatures[5] = 0x65), setting bit 40 makes the
      // controller silently emit zero Controller->Host LE ACL RX frames over UART.
      if (!hasLeFeatures || (leFeatures[5] & 0x18u) == 0u) {
        params[5] = uint8_t(params[5] & ~0x01u);
      }
      if ((params[0] & 0x01u) != 0u) {
        // Keep LE Connection Update Complete (bit 2, 0x04) enabled: bluetoothd's sleep mask (0x61a7b)
        // clears bit 2 and is not restored on wake after BD_VSC_SET_VS_EVENT_MASK fails, leaving
        // post-sleep LE HID reconnects stuck in "Controller connection update pending" at 30 ms.
        params[0] = uint8_t(params[0] | 0x04u);
        if (!hasLeFeatures || (leFeatures[0] & 0x20u) != 0u) params[0] = uint8_t(params[0] | 0x40u);
        if (!hasLeFeatures || (leFeatures[1] & 0x09u) != 0u) params[1] = uint8_t(params[1] | 0x08u);
      }
      // Ensure bit 12 (LE Extended Advertising Report, 0x3e/0x0d) is enabled whenever the host
      // enables LE advertising reports on an Extended-Advertising-capable controller.
      if ((params[0] & 0x02u) != 0u && hasLeFeatures && (leFeatures[1] & 0x10u) != 0u) {
        params[1] = uint8_t(params[1] | 0x10u);
      }
      uint64_t to = 0;
      for (size_t i = 0; i < 8u; ++i) to |= uint64_t(params[i]) << (8u * i);
      ++leMaskCount;
      if (to != from) ++leMaskPatched;
      lastLeMaskFrom = from;
      lastLeMaskTo = to;
      sawLeMaskThisFrame = true;
    } else if (opcode == 0x2006u && plen == 15u) {
      stripRandomOwnAddr(params[5], confirmedRandomAddress);
    } else if (opcode == 0x200bu && plen == 7u) {
      stripRandomOwnAddr(params[5], confirmedRandomAddress);
    } else if (opcode == 0x200cu && plen == 2u) {
      if (params[0] > 1u) params[0] = 1u;
      if (params[1] > 1u) params[1] = 1u;
    } else if (opcode == 0x200du && plen == 25u) {
      stripRandomOwnAddr(params[12], confirmedRandomAddress);
    } else if ((opcode == 0x2036u && plen == 25u) || (opcode == 0x207fu && plen == 27u)) {
      const bool setHasRand =
          (params[0] < 64u && ((advSetRandomMask & (uint64_t(1) << params[0])) != 0)) ||
          (params[0] < kMaxAdvSets && ((advSetRandCachedMask & uint16_t(1u << params[0])) != 0));
      stripRandomOwnAddr(params[10], confirmedRandomAddress || setHasRand);
      if (params[0] < kMaxAdvSets) {
        const uint8_t h = params[0];
        const bool wantRand = (params[10] == 0x01u || params[10] == 0x03u);
        advRandOp = opcode;
        advRandHandle = h;
        // Only replay 0x2035 when the host explicitly set a per-set random address before creating handle h.
        advRandNeedReplay = wantRand && ((advSetRandAppliedMask & uint16_t(1u << h)) == 0u) &&
                            ((advSetRandCachedMask & uint16_t(1u << h)) != 0u);
        advRandTrans = AdvRandTrans::WaitParams;
      }
    } else if (opcode == 0x2041u && plen >= 3u) {
      stripRandomOwnAddr(params[0], confirmedRandomAddress);
    } else if (opcode == 0x2042u && plen == 6u) {
      if (params[0] > 1u) params[0] = 1u;
      if (params[1] > 2u) params[1] = 1u;
    } else if (opcode == 0x2043u && plen >= 10u) {
      stripRandomOwnAddr(params[1], confirmedRandomAddress);
    }
  }

  void onLeRemoteFeatures(const uint8_t *m)
  {
    if (m[1] != 0x00u) return;
    const uint16_t handle = uint16_t(m[2]) | (uint16_t(m[3] & 0x0fu) << 8);
    const int idx = findLeHandle(handle);
    if (idx < 0) return;
    const uint8_t lo = uint8_t(handle & 0xffu);
    const uint8_t hi = uint8_t((handle >> 8) & 0x0fu);
    // bluetoothd ReadRemoteUsedFeaturesCB parks LE links indefinitely in
    // LE_READY_WAIT_FOR_LENGTH / LE_READY_WAIT_FOR_PHY when remote features set DLE (feat0 & 0x20)
    // or 2M PHY (feat1 & 0x01) without 0x3e/0x07 or 0x3e/0x0c (#123 passive peers).
    if ((m[4] & 0x20u) != 0u && (!hasLeFeatures || (leFeatures[0] & 0x20u) != 0u) &&
        (leHandleReadySeen[idx] & 0x01u) == 0u) {
      const uint8_t lenEv[14] = {
          0x04u, 0x3eu, 0x0bu, 0x07u, lo, hi,
          0x1bu, 0x00u, 0x48u, 0x01u,  // MaxTxOctets = 27, MaxTxTime = 0x0148 (328 us)
          0x1bu, 0x00u, 0x48u, 0x01u,  // MaxRxOctets = 27, MaxRxTime = 0x0148 (328 us)
      };
      if (enqueueRx(lenEv, sizeof(lenEv))) {
        leHandleReadySeen[idx] |= 0x01u;
        ++leReadySynth;
      }
    }
    if ((m[5] & 0x01u) != 0u && (!hasLeFeatures || (leFeatures[1] & 0x09u) != 0u) &&
        (leHandleReadySeen[idx] & 0x02u) == 0u) {
      const uint8_t phyEv[9] = {
          0x04u, 0x3eu, 0x06u, 0x0cu, 0x00u, lo, hi,
          0x01u, 0x01u,  // TX_PHY = 1M, RX_PHY = 1M
      };
      if (enqueueRx(phyEv, sizeof(phyEv))) {
        leHandleReadySeen[idx] |= 0x02u;
        ++leReadySynth;
      }
    }
  }

  // Tracks active LE handles, local LE features (0x2003), SCO MTU (0x1005), and LE link-ready events
  // across trial/commit passes (state mutates only when self != nullptr; trial sets stopAfterFrame at 0x3e/0x04).
  // When a corrupt ACL/ISO RX header exceeds kMaxRxFrameBytes, immediately reset RxFramer rather than
  // swallowing up to 65 KiB so subsequent connection/disconnection events stay framed.
  static uint8_t filterRxByte(RxFramer &f, uint8_t b, PianoBtHciShim *self = nullptr, int next = -1)
  {
    if (f.pos == 0) {
      f.hdr[0] = b;
      f.patchCmdMask = false;
      f.watchBufSize = false;
      f.watchLeFeat = false;
      f.watchLeMeta = false;
      f.stopAfterFrame = false;
      switch (b) {
      case 0x04u: f.pos = 1; f.total = 3; break;
      case 0x03u: f.pos = 1; f.total = 4; break;
      case 0x02u:
      case 0x05u: f.pos = 1; f.total = 5; break;
      default:    f.pos = 0; f.total = 0; break;
      }
      return b;
    }
    if (f.pos < sizeof(f.hdr)) f.hdr[f.pos] = b;
    if (f.hdr[0] == 0x04u && f.pos == 2) {
      f.total = 3u + size_t(b);
    } else if (f.hdr[0] == 0x03u && f.pos == 3) {
      f.total = 4u + size_t(b);
    } else if (f.hdr[0] == 0x02u && f.pos == 4) {
      f.total = 5u + (size_t(f.hdr[3]) | (size_t(b) << 8));
      if (f.total > kMaxRxFrameBytes) {
        f.pos = 0;
        f.total = 0;
        return b;
      }
    } else if (f.hdr[0] == 0x05u && f.pos == 4) {
      f.total = 5u + ((size_t(f.hdr[3]) | (size_t(b) << 8)) & 0x3fffu);
      if (f.total > kMaxRxFrameBytes) {
        f.pos = 0;
        f.total = 0;
        return b;
      }
    } else if (enhancedScoLow(f, b) && next == 0x04) {
      b = b == 0x3du ? 0x28u : 0x29u;
    } else if (f.hdr[0] == 0x04u && f.pos == 5 && self && f.total >= 6u && f.hdr[3] == 0x00u) {
      if (f.hdr[1] == 0x05u || f.hdr[1] == 0x03u || f.hdr[1] == 0x2cu) {
        const uint16_t handle = uint16_t(f.hdr[4]) | (uint16_t(b & 0x0fu) << 8);
        self->removeLeHandle(handle);
      }
    } else if (f.hdr[0] == 0x04u && f.pos == 6) {
      // Commit the translation only once the whole Command Status has been accepted.
      if (f.hdr[1] == 0x0fu && f.total == 7u && b == 0x04u) {
        if (f.hdr[5] == 0x3du) f.legacySco &= ~1u;
        if (f.hdr[5] == 0x3eu) f.legacySco &= ~2u;
      }
      if (self && f.hdr[1] == 0x0eu && f.total >= 7u) {
        const uint16_t ccOp = uint16_t(f.hdr[4]) | (uint16_t(f.hdr[5]) << 8);
        if (ccOp == 0x0c03u && f.total == 7u) {
          self->retireReset(false, b);
        } else if (ccOp == 0x2005u && f.total == 7u && self->pendingRandomAddresses) {
          self->completeRandomAddress(b);
        } else if (ccOp == 0x2035u && f.total == 7u) {
          if (self->pendingSetRandCount > 0u) {
            const PendingSetRand slot = self->pendingSetRandQ[self->pendingSetRandHead];
            self->pendingSetRandHead = uint8_t((self->pendingSetRandHead + 1u) % kPendingAdvQueueCap);
            --self->pendingSetRandCount;
            if (b == 0x00u && slot.handle < kMaxAdvSets) {
              const uint8_t h = slot.handle;
              self->advSetRandomMask |= (uint64_t(1) << h);
              for (size_t i = 0; i < 6u; ++i) self->advSetRandAddr[h][i] = slot.addr[i];
              self->advSetRandCachedMask |= uint16_t(1u << h);
              self->advSetRandAppliedMask |= uint16_t(1u << h);
            }
          }
        } else if (ccOp == 0x203cu) {
          if (self->pendingRemoveCount > 0u) {
            const uint8_t h = self->pendingRemoveQ[self->pendingRemoveHead];
            self->pendingRemoveHead = uint8_t((self->pendingRemoveHead + 1u) % kPendingAdvQueueCap);
            --self->pendingRemoveCount;
            if (b == 0x00u) {
              if (h < 64u) self->advSetRandomMask &= ~(uint64_t(1) << h);
              if (h < kMaxAdvSets) {
                self->advSetCreatedMask &= ~uint16_t(1u << h);
                self->advSetRandCachedMask &= ~uint16_t(1u << h);
                self->advSetRandAppliedMask &= ~uint16_t(1u << h);
              }
            }
          }
        } else if (ccOp == 0x203du && b == 0x00u) {
          self->advSetRandomMask = 0;
          self->advSetCreatedMask = 0;
          self->advSetRandCachedMask = 0;
          self->advSetRandAppliedMask = 0;
        }
      } else if (self && f.hdr[1] == 0x0fu && f.total >= 7u) {
        const uint16_t csOp = uint16_t(f.hdr[5]) | (uint16_t(b) << 8);
        if (csOp == 0x0c03u && f.total == 7u) {
          self->retireReset(true, f.hdr[3]);
        } else if (csOp == 0x2005u && f.total == 7u && f.hdr[3] && self->pendingRandomAddresses) {
          self->completeRandomAddress(f.hdr[3]);
        } else if (csOp == 0x2035u && f.total == 7u && self->pendingSetRandCount > 0u) {
          self->pendingSetRandHead = uint8_t((self->pendingSetRandHead + 1u) % kPendingAdvQueueCap);
          --self->pendingSetRandCount;
        } else if (csOp == 0x203cu && self->pendingRemoveCount > 0u) {
          self->pendingRemoveHead = uint8_t((self->pendingRemoveHead + 1u) % kPendingAdvQueueCap);
          --self->pendingRemoveCount;
        }
      }
      if (f.hdr[1] == 0x0eu && f.hdr[2] == 0x44u && f.hdr[4] == 0x02u && f.hdr[5] == 0x10u && b == 0x00u)
        f.patchCmdMask = true;
      else if (f.hdr[1] == 0x0eu && f.hdr[2] == 0x0bu && f.hdr[4] == 0x05u && f.hdr[5] == 0x10u && b == 0x00u)
        f.watchBufSize = true;
      else if (f.hdr[1] == 0x0eu && f.hdr[2] == 0x0cu && f.hdr[4] == 0x03u && f.hdr[5] == 0x20u && b == 0x00u)
        f.watchLeFeat = true;
      else if (self && f.hdr[1] == 0x3eu && f.total >= 7u && f.hdr[4] == 0x00u &&
               (f.hdr[3] == 0x01u || f.hdr[3] == 0x0au || f.hdr[3] == 0x29u)) {
        const uint16_t handle = uint16_t(f.hdr[5]) | (uint16_t(b & 0x0fu) << 8);
        self->addLeHandle(handle);
      }
    } else if (f.patchCmdMask && f.pos == 25) {
      b = uint8_t(b | 0x0cu);
    }

    if (f.hdr[0] == 0x04u && f.hdr[1] == 0x3eu && f.pos >= 3u) {
      if (f.pos == 3u && (b == 0x04u || b == 0x07u || b == 0x0cu)) {
        f.watchLeMeta = true;
        f.leMeta[0] = b;
      } else if (f.watchLeMeta && (f.pos - 3u) < sizeof(f.leMeta)) {
        f.leMeta[f.pos - 3u] = b;
      }
    } else if (f.watchLeFeat && f.pos >= 7u && f.pos < 15u) {
      f.leMeta[f.pos - 7u] = b;
    }

    ++f.pos;
    if (f.pos >= f.total) {
      if (self && f.watchBufSize && f.total == 14) {
        self->scoMtu = f.hdr[9];
        self->scoCapacity = le16(f.hdr + 12);
      }
      if (self && f.hdr[0] == 3 && f.hdr[3] && (!self->scoMtu || f.hdr[3] <= self->scoMtu)) {
        auto *v = self->findVoice(le16(f.hdr + 1));
        if (v && v->cvsd) v->ready = true;
      }
      // Core Spec Vol 4 Part E 7.7.3 and 7.7.5. Commit only complete, successful events.
      if (self && f.hdr[0] == 0x04u && f.total >= 7u && f.hdr[3] == 0x00u) {
        const uint16_t handle = uint16_t(f.hdr[4] | (f.hdr[5] & 0x0fu) << 8);
        if (f.hdr[1] == 0x03u && f.total == 14u && f.hdr[12] == 0x01u)   // ACL, never SCO
          self->connectClassicAcl(handle, f.hdr + 6);
        else if (f.hdr[1] == 0x05u && f.total == 7u) {
          if (auto *acl = self->findClassicAcl(handle)) *acl = ClassicAcl{};
          self->closeVoice(handle);
        } else if (f.hdr[1] == 0x2c && f.total == 20 && (f.hdr[12] == 0 || f.hdr[12] == 2)) {
          self->connectVoice(handle, b == 2);  // Synchronous Connection Complete, last byte Air_Mode
        }
      }
      if (f.watchLeFeat && self && f.total == 15u) {
        for (size_t i = 0; i < 8u; ++i) self->leFeatures[i] = f.leMeta[i];
        self->hasLeFeatures = true;
      } else if (f.watchLeMeta) {
        if (f.leMeta[0] == 0x04u && f.total == 15u) {
          f.stopAfterFrame = true;
          if (self) self->onLeRemoteFeatures(f.leMeta);
        } else if (f.leMeta[0] == 0x07u && f.total == 14u) {
          if (self) {
            const uint16_t handle = uint16_t(f.leMeta[1]) | (uint16_t(f.leMeta[2] & 0x0fu) << 8);
            self->markLeReadySeen(handle, 0x01u);
          }
        } else if (f.leMeta[0] == 0x0cu && f.total == 9u && f.leMeta[1] == 0x00u) {
          if (self) {
            const uint16_t handle = uint16_t(f.leMeta[2]) | (uint16_t(f.leMeta[3] & 0x0fu) << 8);
            self->markLeReadySeen(handle, 0x02u);
          }
        }
      }
      f.pos = 0;
      f.total = 0;
      f.patchCmdMask = false;
      f.watchBufSize = false;
      f.watchLeFeat = false;
      f.watchLeMeta = false;
    }
    return b;
  }

  static void buildExtScanEnable(uint8_t out[10], uint8_t enable, uint8_t filterDup)
  {
    out[0] = 0x01u;
    out[1] = 0x42u;
    out[2] = 0x20u;
    out[3] = 0x06u;
    out[4] = enable ? 0x01u : 0x00u;
    out[5] = enable ? (filterDup > 2u ? 1u : filterDup) : 0x00u;
    out[6] = 0x00u;
    out[7] = 0x00u;
    out[8] = 0x00u;
    out[9] = 0x00u;
  }

  uint16_t expectedReplyOpcode() const
  {
    if (staleOpcode) return staleOpcode;
    if (advRandTrans != AdvRandTrans::Idle)
      return advRandTrans == AdvRandTrans::WaitParams ? advRandOp : 0x2035u;
    if (scanTrans == ScanTrans::Idle) return 0;
    return scanTrans == ScanTrans::WaitParams ? 0x2041u : 0x2042u;
  }

  void stageSynthTx(const uint8_t *cmd, size_t len)
  {
    for (size_t i = 0; i < len; ++i) synthTxBuf[i] = cmd[i];
    synthTxLen = len;
  }

  template <size_t N>
  void queueReply(const uint8_t (&ev)[N])
  {
    static_assert(N <= sizeof(deferredReply), "translated reply too large");
    const size_t len = 3u + ev[2];
    if (enqueueRx(ev, len)) return;
    // No further host frame can start until drainRx appends this entire CC.
    for (size_t i = 0; i < len; ++i) deferredReply[i] = ev[i];
    deferredReplyLen = len;
  }

  void completeScanReply(uint8_t ncmd, uint8_t status)
  {
    const bool srs = scanReplyOpcode == 0xfdd0u;
    const uint8_t ev[9] = {0x04u, 0x0eu, uint8_t(srs ? 0x06u : 0x04u), ncmd, uint8_t(scanReplyOpcode & 0xffu),
                           uint8_t(scanReplyOpcode >> 8), status, 0x04u, scanReplySub2};
    queueReply(ev);
    scanTrans = ScanTrans::Idle;
  }

  void onScanTransComplete(uint8_t ncmd, uint8_t status)
  {
    if (scanTrans == ScanTrans::WaitDisable) {
      if (status != 0x00u) {
        completeScanReply(ncmd, status);
        return;
      }
      leScanActive = false;
      scanTrans = ScanTrans::WaitParams;
      stageSynthTx(scanParamsCmd, sizeof(scanParamsCmd));
    } else if (scanTrans == ScanTrans::WaitParams) {
      if (status != 0x00u) {
        leScanActive = false;
        completeScanReply(ncmd, status);
      } else {
        uint8_t enCmd[10];
        buildExtScanEnable(enCmd, 1u, scanTargetFilterDup);
        scanTrans = ScanTrans::WaitFinalEnable;
        stageSynthTx(enCmd, sizeof(enCmd));
      }
    } else if (scanTrans == ScanTrans::WaitFinalEnable) {
      if (status == 0x00u) leScanActive = (scanTargetEnable != 0u);
      completeScanReply(ncmd, status);
    }
  }

  void sendFinalScanEnable(uint8_t enable, uint8_t filterDup)
  {
    buildExtScanEnable(txBuf, enable, filterDup);
    txHave = 10u;
    txNeed = 10u;
    txReady = true;
    scanTrans = ScanTrans::WaitFinalEnable;
  }

  // _BCM_OlympicLESetScanEnable (0xfe29), which bluetoothd uses from the second power-on of one process on, when it has read the
  // chip: enable and its cores, 1 legacy or 2 extended, filter duplicates. The interval and window are zero, as it has set the
  // parameters with 0x2041 before.
  void startBcmScanTranslation(const uint8_t *params)
  {
    scanReplyOpcode = 0xfe29u;
    scanTargetEnable = params[0] ? 1u : 0u;
    ++scanTranslated;
    ++vscCount;
    sendFinalScanEnable(scanTargetEnable, params[2]);
  }

  // Translates SRS _SRS_LESetScanEnable (0xfdd0 sub 0x04 0x01, plen=11) and
  // _SRS_LESetScanEnableWithParametersMultiCore (0xfdd0 sub 0x04 0x39, plen>=20)
  // into standard BT 5.0 Extended Scan commands (0x2041 + 0x2042).
  void startSrsScanTranslation(uint8_t sub2, uint8_t enable, uint8_t filterDup, uint8_t scanType,
                               uint8_t oat, uint8_t filterPolicy, uint16_t interval, uint16_t window)
  {
    enable = enable ? 1u : 0u;
    filterDup = filterDup > 2u ? 1u : filterDup;
    scanType = scanType ? 1u : 0u;
    stripRandomOwnAddr(oat, confirmedRandomAddress);
    filterPolicy = uint8_t(filterPolicy & 0x03u);
    // BT Core Spec Vol 4 Part E 7.8.64: minimum LE Extended Scan interval/window is 0x0004 (2.5 ms);
    // fall back to 0x0010 (10 ms) when the SRS VSC leaves either field below spec minimum.
    if (interval < 0x0004u) interval = 0x0010u;
    if (window < 0x0004u) window = 0x0010u;
    if (window > interval) window = interval;

    scanReplyOpcode = 0xfdd0u;
    scanReplySub2 = sub2;
    scanTargetEnable = enable;
    scanTargetFilterDup = filterDup;
    ++scanTranslated;
    ++vscCount;

    if (!enable) {
      sendFinalScanEnable(0u, 0u);
      return;
    }

    scanParamsCmd[0] = 0x01u;
    scanParamsCmd[1] = 0x41u;
    scanParamsCmd[2] = 0x20u;
    scanParamsCmd[3] = 0x08u;
    scanParamsCmd[4] = oat;
    scanParamsCmd[5] = filterPolicy;
    scanParamsCmd[6] = 0x01u;  // LE 1M PHY
    scanParamsCmd[7] = scanType;
    scanParamsCmd[8] = uint8_t(interval & 0xffu);
    scanParamsCmd[9] = uint8_t((interval >> 8) & 0xffu);
    scanParamsCmd[10] = uint8_t(window & 0xffu);
    scanParamsCmd[11] = uint8_t((window >> 8) & 0xffu);

    if (leScanActive) {
      buildExtScanEnable(txBuf, 0u, 0u);
      txHave = 10u;
      txNeed = 10u;
      txReady = true;
      scanTrans = ScanTrans::WaitDisable;
    } else {
      for (size_t i = 0; i < sizeof(scanParamsCmd); ++i) txBuf[i] = scanParamsCmd[i];
      txHave = sizeof(scanParamsCmd);
      txNeed = sizeof(scanParamsCmd);
      txReady = true;
      scanTrans = ScanTrans::WaitParams;
    }
  }

  bool tryStartSrsScanTranslation(const uint8_t *params, uint8_t plen)
  {
    if (plen == 11u && params[0] == 0x04u && params[1] == 0x01u) {
      const uint16_t interval = uint16_t(params[7]) | (uint16_t(params[8]) << 8);
      const uint16_t window = uint16_t(params[9]) | (uint16_t(params[10]) << 8);
      startSrsScanTranslation(0x01u, params[2], params[3], params[4], params[5], params[6], interval, window);
      return true;
    }
    if (plen >= 20u && params[0] == 0x04u && params[1] == 0x39u) {
      // MultiCore wire layout: [0..1]=04 39, [3]=dup_filter, [9]=core0_en, [13]=priority,
      // [16]=own_addr_type, [17]=filter_policy, [18]=scanning_phys, [19]=0,
      // [20]=scan_type, [21..22]=interval, [23..24]=window, [25]=flags (when scanning_phys != 0).
      const bool core0On = (params[9] != 0u) && (params[18] != 0u) && (plen >= 26u);
      if (!core0On) {
        startSrsScanTranslation(0x39u, 0u, 0u, 0u, 0u, 0u, 0u, 0u);
      } else {
        const uint16_t interval = uint16_t(params[21]) | (uint16_t(params[22]) << 8);
        const uint16_t window = uint16_t(params[23]) | (uint16_t(params[24]) << 8);
        startSrsScanTranslation(0x39u, 1u, params[3], params[20], params[16], params[17], interval, window);
      }
      return true;
    }
    return false;
  }

  template <class Deliver>
  bool drainHeldRx(Deliver &&deliver)
  {
    while (replyFlushPos < replyFlushLen) {
      uint8_t tmp[8];
      const size_t rem = replyFlushLen - replyFlushPos;
      RxFramer trial = rxFramer;
      trial.stopAfterFrame = false;
      for (size_t i = 0; i < rem; ++i) {
        const uint8_t *q = replyFlush + replyFlushPos + i;
        tmp[i] = filterRxByte(trial, q[0], nullptr, i + 1u < rem ? q[1] : -1);
      }
      const size_t took = deliver(tmp, rem);
      for (size_t i = 0; i < took; ++i)
        (void)filterRxByte(rxFramer, replyFlush[replyFlushPos + i], this);
      replyFlushPos += took;
      if (took < rem) return false;
    }
    replyFlushPos = 0;
    replyFlushLen = 0;
    return true;
  }

  // Decide ownership of a whole CC/CS before a single byte can reach the
  // TTY or the address FIFO. Leave host-visible events in replyHold.
  void finishReply(bool isCmdStatus)
  {
    const uint16_t opcode = le16(replyHold + (isCmdStatus ? 5 : 4));
    if (!isCmdStatus && !validCompletion(opcode, replyHold + 6, replyHoldLen - 6)) return;
    if (opcode == 0x0c03u && pendingResets()) {
      if (!isCmdStatus && resetPending() && pendingResets() == 1) recovery = Recovery::ResetReceived;
      if (orphanResetCount) {
        for (size_t i = 0; i < replyHoldLen; ++i) (void)filterRxByte(rxFramer, replyHold[i], this);
        replyHoldLen = 0;
      }
      return;
    }

    // Direct sends can precede a translation on the same wire. No new
    // command can reuse an orphaned opcode until its last reply drains.
    DirectReplies *direct = directReplies(opcode);
    if (direct && direct->pending) {
      if (scanEnable(opcode) && !isCmdStatus && !replyHold[6]) leScanActive = direct->enable;
      --direct->pending;
      if (direct->received) --direct->received;
      if (!direct->orphaned) return;
      direct->orphaned = direct->pending != 0;
    } else if (staleOpcode && opcode == staleOpcode) {
      staleOpcode = 0;
      translationReceived = false;
    } else {
      if (translationSent() && opcode == expectedReplyOpcode()) finishTranslation(isCmdStatus);
      return;
    }
    replyHoldLen = 0;
    if (!fencedOpcode() && recovery == Recovery::WaitLate) recovery = Recovery::Drained;
  }

  void finishTranslation(bool isCmdStatus)
  {
    const uint8_t ncmd = isCmdStatus ? replyHold[4] : replyHold[3];
    // A status event in place of the required completion cannot indicate success.
    const uint8_t status = isCmdStatus ? (replyHold[3] ? replyHold[3] : 0x01u) : replyHold[6];
    if (scanTrans != ScanTrans::Idle) {
      replyHoldLen = 0;
      onScanTransComplete(ncmd, status);
      return;
    }

    const uint16_t mask = uint16_t(1u << advRandHandle);  // bounded by kMaxAdvSets on entry
    if (advRandTrans == AdvRandTrans::WaitParams) {
      // A rejected 0x2036/0x207f (short CC or CS) goes back verbatim.
      if (replyHoldLen == 8u && !status) {
        advSetCreatedMask |= mask;
        if (advRandNeedReplay && (advSetRandCachedMask & mask)) {
          for (size_t i = 0; i < 8u; ++i) advRandReply[i] = replyHold[i];
          const uint8_t *addr = advSetRandAddr[advRandHandle];
          const uint8_t cmd[] = {0x01u, 0x35u, 0x20u, 0x07u, advRandHandle,
                                 addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]};
          replyHoldLen = 0;
          advRandTrans = AdvRandTrans::WaitSetRand;
          ++advRandReplayed;
          stageSynthTx(cmd, sizeof(cmd));
          return;
        }
      }
    } else {
      // Return the held parameters CC with the result of the synthetic 0x2035.
      if (!status) advSetRandAppliedMask |= mask;
      for (size_t i = 0; i < 8u; ++i) replyHold[i] = advRandReply[i];
      replyHoldLen = 8u;
      replyHold[3] = ncmd;
      replyHold[6] = status;
    }
    advRandTrans = AdvRandTrans::Idle;
  }

  template <class Deliver>
  size_t forwardRealRx(const uint8_t *p, size_t n, Deliver &&deliver)
  {
    if (!drainHeldRx(deliver)) return 0;
    size_t totalAccepted = 0;
    while (totalAccepted < n) {
      if (!drainHeldRx(deliver)) break;
      if (canDrainRx() && replyHoldLen == 0) break;

      if (watchingReplies() && rxFramer.pos == 0 &&
          (replyHoldLen > 0 || p[totalAccepted] == 0x04u)) {
        const uint8_t b = p[totalAccepted++];
        replyHold[replyHoldLen++] = b;
        const bool isCmdStatus = (replyHoldLen >= 2u && replyHold[1] == 0x0fu);
        bool mismatch = false;
        if (replyHoldLen == 2u && replyHold[1] != 0x0eu && replyHold[1] != 0x0fu) {
          mismatch = true;
        } else if (replyHoldLen == 3u) {
          // 0x2036/0x207f return 5-byte CC (status + tx_power) on supported commands, or a 4-byte
          // error CC / Command Status (0x0f, plen=4) on unsupported/rejected commands.
          mismatch = replyHold[2] != 4u && (isCmdStatus || replyHold[2] != 5u);
        } else if (!isCmdStatus && replyHoldLen == 6u) {
          // Stream unrelated completions as soon as their opcode is known.
          const uint16_t op = le16(replyHold + 4);
          const DirectReplies *direct = directReplies(op);
          mismatch = op != expectedReplyOpcode() && !(direct && direct->pending) && !(pendingResets() && op == 0x0c03u);
        }
        if (!mismatch) {
          if (replyHoldLen < 3u || replyHoldLen != 3u + size_t(replyHold[2])) continue;
          finishReply(isCmdStatus);
        }
        if (replyHoldLen) {
          for (size_t i = 0; i < replyHoldLen; ++i) replyFlush[i] = replyHold[i];
          replyFlushPos = 0;
          replyFlushLen = replyHoldLen;
          replyHoldLen = 0;
          if (!drainHeldRx(deliver)) break;
        }
        continue;
      }

      uint8_t tmp[256];
      const size_t rem = n - totalAccepted;
      const size_t limit = rem < sizeof(tmp) ? rem : sizeof(tmp);
      size_t chunk = limit;
      RxFramer trial = rxFramer;
      trial.stopAfterFrame = false;
      for (size_t i = 0; i < limit; ++i) {
        const uint8_t *q = p + totalAccepted + i;
        const int next = i + 1u < rem ? q[1] : -1;
        if (next < 0 && enhancedScoLow(trial, q[0])) {
          chunk = i;
          break;
        }
        tmp[i] = filterRxByte(trial, q[0], nullptr, next);
        if (trial.stopAfterFrame || (trial.pos == 0 && (rxLen || watchingReplies()))) {
          chunk = i + 1u;
          break;
        }
      }
      if (chunk == 0) break;
      const size_t took = deliver(tmp, chunk);
      for (size_t i = 0; i < took; ++i)
        (void)filterRxByte(rxFramer, p[totalAccepted + i], this);
      totalAccepted += took;
      if (took < chunk) break;
    }
    return totalAccepted;
  }

  bool enqueueRx(const uint8_t *data, size_t len)
  {
    if (len > kRxBufBytes - rxLen) return false;
    for (size_t i = 0; i < len; ++i)
      rxBuf[(rxHead + rxLen + i) % kRxBufBytes] = data[i];
    rxLen += len;
    return true;
  }

  template <class Deliver>
  size_t drainRx(Deliver &&deliver)
  {
    size_t drained = 0;
    while (rxLen) {
      const size_t contig = kRxBufBytes - rxHead;
      const size_t chunk = rxLen < contig ? rxLen : contig;
      const size_t took = deliver(rxBuf + rxHead, chunk);
      if (!took) break;
      rxHead = (rxHead + took) % kRxBufBytes;
      rxLen -= took;
      drained += took;
      if (deferredReplyLen && enqueueRx(deferredReply, deferredReplyLen)) deferredReplyLen = 0;
    }
    return drained;
  }

  // mSBC on this link's next voice link; enhanceScoCmd asks for it.
  void setWideBand(bool on, const uint8_t *le16)
  {
    const uint16_t handle = uint16_t(le16[0] | (le16[1] & 0x0fu) << 8);
    if (auto *acl = findClassicAcl(handle)) acl->wideBand = on;
  }

  bool handleVsc(uint16_t opcode, const uint8_t *params, uint8_t plen)
  {
    uint8_t ev[16] = {};
    size_t evLen = 0;
    ev[0] = 0x04u;
    ev[1] = 0x0eu;
    ev[3] = 0x01u;
    ev[4] = uint8_t(opcode & 0xffu);
    ev[5] = uint8_t((opcode >> 8) & 0xffu);
    ev[6] = 0x00u;

    switch (opcode) {
    case 0x0c5au:
      ev[2] = 5u;
      ev[7] = 0x00u;  // Erroneous Data Reporting disabled on WCN7860
      evLen = 8u;
      break;
    case 0x0c5bu:
    case 0xfc01u:
    case 0xfc1au:  // SRS Write_BD_ADDR (_SRS_WriteBDAddr, 6 B)
      ev[2] = 4u;
      evLen = 7u;
      break;
    case 0xfc1cu:  // Broadcom Write_SCO_PCM_INT_Param (Linux drivers/bluetooth/btbcm.c, 5 B)
    case 0xfc1eu:  // Broadcom Write_PCM_Data_Format_Param (CYW43xx / Android libbt-vendor, 5 B)
      ev[2] = 4u;
      if (plen != 5u) ev[6] = 0x12u;  // Invalid HCI Command Parameters
      evLen = 7u;
      break;
    case 0xfc7eu:  // Broadcom Enable_WBS (CYW43xx / Android libbt-vendor, 1..3 B)
      ev[2] = 4u;
      if (plen < 1u || plen > 3u) ev[6] = 0x12u;
      evLen = 7u;
      break;
    case 0xfc79u:
      ev[2] = 10u;
      ev[7] = kBcm4388C2ChipId;
      ev[8] = 0x01u;
      ev[9] = 0x00u;
      ev[10] = 0x01u;
      ev[11] = 0x01u;
      ev[12] = 0x00u;
      evLen = 13u;
      break;
    case 0xfc5au:
      ev[2] = 12u;
      ev[7] = kBcm4388C2ChipId;
      ev[8] = 0x01u;
      evLen = 15u;
      break;
    case 0xfd02u:  // _BCM_WriteWBSEnable: enable, codec (2 B), connection handle
      ev[2] = 4u;
      if (plen == 5u) setWideBand(params[0] != 0u, params + 3);
      else ev[6] = 0x12u;
      evLen = 7u;
      break;
    case 0xfdd0u:  // SRS multiplexed VSC: _SRS_SubOpcodeChecker requires echoing [sub1, sub2] after status.
      if (plen >= 2u && params[0] == 0x01u && params[1] == 0x17u) {
        // _SRS_ReadVerboseConfigVersionInfo: ev[9] = kBcm4388C2ChipId (0xb8) satisfies the
        // Broadcom callback (w1 -> chipset 0x18 BCM_4388C2 when customization falls back on UART)
        // while w3 = 0x79b8 satisfies the SRS callback (keeps SRS_7932 0x1389).
        ev[2] = 9u;
        ev[7] = 0x01u;
        ev[8] = 0x17u;
        ev[9] = kBcm4388C2ChipId;
        ev[10] = 0x79u;
        ev[11] = 0x01u;
        evLen = 12u;
      } else if (plen >= 2u) {
        if (plen == 5u && params[0] == 0x07u && params[1] == 0x04u)
          setWideBand(params[2] != 0u, params + 3);   // _SRS_WriteWBSEnable
        else ev[6] = 0x01u;  // Unknown HCI Command with echoed sub-opcodes
        ev[2] = 6u;
        ev[7] = params[0];
        ev[8] = params[1];
        evLen = 9u;
      } else {
        ev[6] = 0x01u;
        ev[2] = 4u;
        evLen = 7u;
      }
      break;
    default:
      ev[6] = 0x01u;  // Unknown HCI Command
      ev[2] = 4u;
      evLen = 7u;
      break;
    }
    if (!enqueueRx(ev, evLen)) return false;
    ++vscCount;
    return true;
  }

  static size_t headerSize(uint8_t type)
  {
    switch (type) {
    case 0x01u:
    case 0x03u: return 4u;
    case 0x02u:
    case 0x05u: return 5u;
    default:    return 0u;
    }
  }

  static size_t frameTotal(const uint8_t *hdr)
  {
    switch (hdr[0]) {
    case 0x01u:
    case 0x03u: return 4u + size_t(hdr[3]);
    case 0x02u: return 5u + (size_t(hdr[3]) | (size_t(hdr[4]) << 8));
    case 0x05u: return 5u + ((size_t(hdr[3]) | (size_t(hdr[4]) << 8)) & 0x3fffu);
    default:    return 0u;
    }
  }

  // Keep one conflicting command unmodified while looking for Reset. A
  // second one exceeds the returned credit. Retire the older one explicitly
  // in host order, preserving the SRS sub-opcodes and the original deadline.
  bool holdCommand(uint64_t now)
  {
    const bool displaced = heldLen != 0;
    if (displaced) {
      const bool srs = heldCommand[1] == 0xd0 && heldCommand[2] == 0xfd && heldLen >= 6;
      const uint8_t ev[] = {4, 0x0e, uint8_t(srs ? 6 : 4), 1, heldCommand[1], heldCommand[2],
                            3, heldCommand[4], heldCommand[5]};
      queueReply(ev);
    } else {
      replyDeadlineUs = now + kReplyTimeoutUs;
    }
    for (size_t i = 0; i < txHave; ++i) heldCommand[i] = txBuf[i];
    heldLen = txHave;
    txHave = txNeed = 0;
    return displaced;
  }

  // Pulls bytes from the host TX FIFO into one complete H4 frame:
  //   0 = FIFO empty or incomplete frame (or oversized payload still draining),
  //   1 = forward txBuf[0..txHave) to WCN7860,
  //   2 = intercepted command (synthetic reply queued).
  template <class Take>
  int pullFrame(Take &&take, uint64_t now = 0)
  {
    for (auto &v : voices)
      while (v.count && now >= v.packets[v.head].expires) v.pop();
    if (txReady) return 1;
    if (synthTxLen > 0) {
      for (size_t i = 0; i < synthTxLen; ++i) txBuf[i] = synthTxBuf[i];
      txHave = synthTxLen;
      txNeed = synthTxLen;
      synthTxLen = 0;
      txReady = true;
      return 1;
    }
    if (hostBlocked()) return 0;
    scanHeld = false;
    for (;;) {
      while (txDiscard > 0) {
        const uint32_t want = txDiscard < kTxBufBytes ? uint32_t(txDiscard) : uint32_t(kTxBufBytes);
        const size_t got = take(txBuf, want);
        txDiscard -= got;
        if (got < want) return 0;
      }
      if (!txHave && heldLen && !fencedOpcode()) {
        for (size_t i = 0; i < heldLen; ++i) txBuf[i] = heldCommand[i];
        txHave = txNeed = heldLen;
        heldLen = 0;
      }
      for (auto &voice : voices) {
        if (txHave || !voice.count || !voice.ready) continue;
        const auto *frame = voice.packets[voice.head].data;
        txHave = txNeed = 4u + frame[3];
        for (size_t i = 0; i < txHave; ++i) txBuf[i] = frame[i];
        voice.pop();
        voice.ready = false;
        txReady = true;
        return 1;
      }
      if (txHave == 0) {
        uint8_t type = 0;
        if (!take(&type, 1u)) return 0;
        const size_t hdr = headerSize(type);
        if (!hdr) continue;  // Drop unknown H4 indicator instead of forwarding to WCN7860.
        if (type == 3)
          for (auto &v : voices) v.predatesLink = false;
        txBuf[0] = type;
        txHave = 1;
        txNeed = hdr;
      }
      const size_t hdr = headerSize(txBuf[0]);
      if (txHave < hdr) {
        const size_t got = take(txBuf + txHave, uint32_t(hdr - txHave));
        txHave += got;
        if (txHave < hdr) return 0;
        txNeed = frameTotal(txBuf);
        if (!txNeed || txNeed > kTxBufBytes) {
          txDiscard = txNeed > txHave ? (txNeed - txHave) : 0;
          txHave = 0;
          txNeed = 0;
          continue;  // Drain and drop oversized frame completely so payload never desyncs framing.
        }
      }
      if (txHave < txNeed) {
        const size_t got = take(txBuf + txHave, uint32_t(txNeed - txHave));
        txHave += got;
        if (txHave < txNeed) return 0;
      }
      sawLeMaskThisFrame = false;
      if (txBuf[0] == 0x01u && txNeed >= 4u) {
        const uint16_t opcode = uint16_t(txBuf[1]) | (uint16_t(txBuf[2]) << 8);
        // Keep pulling complete H4 frames so a retry cannot hide a recovery
        // Reset. Only one physical translation may own the CC/CS matcher.
        if (fencedOpcode()) {
          const DirectReplies *direct = directReplies(opcode);
          if ((staleOpcode && opcode == staleOpcode) || (direct && direct->orphaned) ||
              opcode == 0xfe29u || opcode == 0x2036u || opcode == 0x207fu ||
              (opcode == 0xfdd0u && txNeed >= 6 && txBuf[4] == 4)) {
            if (holdCommand(now)) return 2;
            continue;
          }
        }
        // Preserve the recovery path above, where a Reset must be able to pass a stale retry.
        const bool srsScan = opcode == 0xfdd0u && ((txBuf[3] == 11 && txBuf[5] == 1) ||
                             (txBuf[3] >= 20 && txBuf[5] == 0x39)) && txBuf[4] == 4;
        const bool bcmScan = opcode == 0xfe29u && txBuf[3] == 9;
        if ((srsScan || bcmScan || scanEnable(opcode)) && pendingScan()) {
          scanHeld = true;
          replyDeadlineUs = now + kReplyTimeoutUs;
          return 0;
        }
        if (opcode == 0xfdd0u && tryStartSrsScanTranslation(txBuf + 4, txBuf[3])) {
          return 1;
        }
        if (bcmScan) {
          startBcmScanTranslation(txBuf + 4);
          return 1;
        }
        if ((opcode >> 10) == 0x3fu || opcode == 0x0c5au || opcode == 0x0c5bu) {
          if (handleVsc(opcode, txBuf + 4, txBuf[3])) {
            txHave = 0;
            txNeed = 0;
            return 2;
          }
          return 0;
        }
        if (opcode == 0x2035u && txBuf[3] == 7u && txBuf[4] < kMaxAdvSets &&
            (advSetCreatedMask & uint16_t(1u << txBuf[4])) == 0u) {
          // Apple bluetoothd pre-programs per-set random addresses (0x2035) before creating
          // the advertising set with 0x2036/0x207f. WCN7860 follows BT Core Spec §7.8.52
          // strictly and rejects 0x2035 with 0x42 (Unknown Advertising Identifier) until the
          // set exists, causing subsequent 0x2039 Enable to fail with 0x12. Cache the address
          // locally and replay 0x2035 automatically after 0x2036/0x207f creates the set.
          const uint8_t h = txBuf[4];
          const uint8_t ev[7] = {0x04u, 0x0eu, 0x04u, 0x01u, 0x35u, 0x20u, 0x00u};
          if (!enqueueRx(ev, sizeof(ev))) return 0;
          advSetRandomMask |= (uint64_t(1) << h);
          for (size_t i = 0; i < 6u; ++i) advSetRandAddr[h][i] = txBuf[5u + i];
          advSetRandCachedMask |= uint16_t(1u << h);
          advSetRandAppliedMask &= ~uint16_t(1u << h);
          txHave = 0;
          txNeed = 0;
          return 2;
        }
        // A staged 0x2005 may be discarded on close. Count it only after UART transmission.
        if (opcode != 0x2005u) sanitizeStandardCmd(opcode, txBuf + 4, txBuf[3]);
        enhanceScoCmd(opcode);
      } else if (txBuf[0] == 0x02u && txNeed >= 5u) {
        // Bluetooth Core Spec Vol 4 Part E 5.4.2: Host-to-Controller ACL on an LE-U logical link
        // allows only PB = 0b00 (start non-auto-flushable) and 0b01 (continuation), never PB = 0b10.
        const uint16_t handle = uint16_t(txBuf[1]) | (uint16_t(txBuf[2] & 0x0fu) << 8);
        if (isLeHandle(handle) && (txBuf[2] & 0x30u) == 0x20u) {
          txBuf[2] = uint8_t(txBuf[2] & ~0x30u);
          ++leAclPbFixed;
        }
      } else if (txBuf[0] == 0x03u) {
        if (txBuf[3] && (!scoMtu || txBuf[3] <= scoMtu)) {
          auto *v = findVoice(le16(txBuf + 1));
          // Preserve raw passthrough until the first synchronous event.
          // Once tracking links, never pass closed or untracked handles.
          if (!sawVoiceLink || (v && !v->predatesLink && !v->cvsd)) {
            txReady = true;
            return 1;
          }
          if (v && !v->predatesLink && v->cvsd) v->enqueue(txBuf, now);
        }
        // Keep draining the tty so ACL and Disconnect can pass waiting speech.
        txHave = 0;
        txNeed = 0;
        continue;
      }
      txReady = true;
      return 1;
    }
  }

  void consumeForwarded(uint64_t now = 0)
  {
    if (translating()) {
      recovery = Recovery::None;
      translationReceived = false;
      replyDeadlineUs = now + kReplyTimeoutUs;
    } else if (txBuf[0] == kH4Command) {
      if (le16(txBuf + 1) == 0x2005u) sanitizeStandardCmd(0x2005u, txBuf + 4, txBuf[3]);
      if (DirectReplies *direct = directReplies(le16(txBuf + 1))) {
        ++direct->pending;
        if (scanEnable(direct->opcode)) direct->enable = txHave > 4 && txBuf[4] != 0;
      }
    }
    if (txHave == 4 && txBuf[0] == 1 && txBuf[1] == 3 && txBuf[2] == 0x0c && !txBuf[3]) {
      if (pendingResets() == size_t(-1)) {
        recovery = Recovery::Failed;  // Never wrap and misattribute a later CC.
      } else if (recovery == Recovery::None && !directPending()) {
        ++activeResetCount;
        resetControllerState();
      } else {
        // Core Vol 4 Part E 7.3.2. A Reset is outstanding only after GENI
        // reports TX done. No other command may pass it until its CC.
        recovery = Recovery::WaitReset;
        ++activeResetCount;
        replyDeadlineUs = now + kReplyTimeoutUs;
      }
    }
    txHave = 0;
    txNeed = 0;
    txReady = false;
  }
};

}  // namespace sm8750bt
