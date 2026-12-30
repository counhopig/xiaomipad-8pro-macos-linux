// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PianoBtHciShim.h"
#include "PianoBtUartIrq.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

namespace {

using sm8750bt::PianoBtHciShim;

struct Fifo {
  std::vector<uint8_t> bytes;
  size_t pos = 0;

  void push(const uint8_t *p, size_t n) { bytes.insert(bytes.end(), p, p + n); }
  void push(std::initializer_list<uint8_t> il) { bytes.insert(bytes.end(), il.begin(), il.end()); }

  uint32_t take(uint8_t *out, uint32_t max)
  {
    const size_t avail = bytes.size() - pos;
    const size_t n = avail < max ? avail : max;
    if (n) {
      std::memcpy(out, bytes.data() + pos, n);
      pos += n;
    }
    return uint32_t(n);
  }
};

static void drainAllTx(PianoBtHciShim &shim, Fifo &txIn, std::vector<std::vector<uint8_t>> &forwarded,
                       std::vector<uint8_t> &shimRx)
{
  for (;;) {
    const int action = shim.pullFrame([&](uint8_t *dst, uint32_t max) { return txIn.take(dst, max); });
    if (action == 0) break;
    if (action == 2) {
      shim.drainRx([&](const uint8_t *p, size_t n) {
        shimRx.insert(shimRx.end(), p, p + n);
        return n;
      });
      continue;
    }
    assert(action == 1);
    forwarded.emplace_back(shim.txBuf, shim.txBuf + shim.txHave);
    shim.consumeForwarded();
  }
}

static void testVscAndRxFramerAcrossSessions()
{
  PianoBtHciShim shim;
  shim.resetController();

  Fifo txIn;
  txIn.push({0x01, 0x03, 0x0c, 0x00});              // HCI_Reset -> forwarded
  txIn.push({0x01, 0x79, 0xfc, 0x00});              // Broadcom verbose config -> 0xb8 (BCM_4388C2)
  txIn.push({0x01, 0x5a, 0x0c, 0x00});              // Read_Default_Erroneous_Data_Reporting -> 0x00 (disabled)
  txIn.push({0x01, 0x5b, 0x0c, 0x01, 0x01});        // Write_Default_Erroneous_Data_Reporting -> 0x00
  txIn.push({0x01, 0x5a, 0xfc, 0x00});              // Broadcom extended config -> 0xb8 (BCM_4388C2)
  txIn.push({0x01, 0x01, 0xfc, 0x06, 1, 2, 3, 4, 5, 6});  // Broadcom Write_BD_ADDR -> 0x00
  txIn.push({0x01, 0x1a, 0xfc, 0x06, 6, 5, 4, 3, 2, 1});  // SRS Write_BD_ADDR -> 0x00
  txIn.push({0x01, 0xd0, 0xfd, 0x02, 0x01, 0x17});        // SRS ReadVerboseConfigVersionInfo -> 0x79b8 (0xb8/SRS_7932) rev 1
  txIn.push({0x01, 0xd0, 0xfd, 0x04, 0x02, 0x99, 0xaa, 0xbb});  // Other SRS 0xfdd0 -> 0x01 echoing [sub1, sub2]
  txIn.push({0x01, 0xd0, 0xfd, 0x01, 0x05});              // Short SRS 0xfdd0 (<2 B) -> 0x01
  txIn.push({0x01, 0x2e, 0xfc, 0x00});              // Broadcom Download_Minidriver -> 0x01 Unknown Command
  txIn.push({0x01, 0x01, 0x10, 0x00});              // Read_Local_Version_Information -> forwarded

  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);

  assert(toCtrl.size() == 2);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x03, 0x0c, 0x00}));
  assert((toCtrl[1] == std::vector<uint8_t>{0x01, 0x01, 0x10, 0x00}));
  assert(shim.vscCount == 10);

  const std::vector<uint8_t> expectedVsc = {
      0x04, 0x0e, 0x0a, 0x01, 0x79, 0xfc, 0x00, 0xb8, 0x01, 0x00, 0x01, 0x01, 0x00,
      0x04, 0x0e, 0x05, 0x01, 0x5a, 0x0c, 0x00, 0x00,
      0x04, 0x0e, 0x04, 0x01, 0x5b, 0x0c, 0x00,
      0x04, 0x0e, 0x0c, 0x01, 0x5a, 0xfc, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x04, 0x0e, 0x04, 0x01, 0x01, 0xfc, 0x00,
      0x04, 0x0e, 0x04, 0x01, 0x1a, 0xfc, 0x00,
      0x04, 0x0e, 0x09, 0x01, 0xd0, 0xfd, 0x00, 0x01, 0x17, 0xb8, 0x79, 0x01,
      0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x01, 0x02, 0x99,
      0x04, 0x0e, 0x04, 0x01, 0xd0, 0xfd, 0x01,
      0x04, 0x0e, 0x04, 0x01, 0x2e, 0xfc, 0x01,
  };
  assert(toHost == expectedVsc);

  // Read_Local_Version_Information (0x1001) passes WCN7860's real 0x7fab LMP_Subversion unchanged.
  const uint8_t wcnVersionReply[15] = {
      0x04, 0x0e, 0x0c, 0x01, 0x01, 0x10, 0x00,
      0x0e, 0x00, 0x00, 0x0e, 0x1d, 0x00, 0xab, 0x7f,
  };
  std::vector<uint8_t> verOut;
  shim.forwardRealRx(wcnVersionReply, sizeof(wcnVersionReply), [&](const uint8_t *p, size_t n) {
    verOut.insert(verOut.end(), p, p + n);
    return n;
  });
  assert(verOut.size() == sizeof(wcnVersionReply));
  assert(std::memcmp(verOut.data(), wcnVersionReply, sizeof(wcnVersionReply)) == 0);

  // Read_Local_Supported_Commands (0x1002) split across resetSession() (BlueTool close -> bluetoothd open),
  // followed by an ACL packet embedding a look-alike 0x1002 Command Complete that must stay untouched.
  std::vector<uint8_t> rxStream(71, 0x00);
  rxStream[0] = 0x04;
  rxStream[1] = 0x0e;
  rxStream[2] = 0x44;
  rxStream[3] = 0x01;
  rxStream[4] = 0x02;
  rxStream[5] = 0x10;
  rxStream[6] = 0x00;
  rxStream[25] = 0x83;
  std::vector<uint8_t> fakeAcl(5 + 71, 0x00);
  fakeAcl[0] = 0x02;
  fakeAcl[1] = 0x40;
  fakeAcl[2] = 0x20;
  fakeAcl[3] = 71;
  std::memcpy(fakeAcl.data() + 5, rxStream.data(), 71);
  rxStream.insert(rxStream.end(), fakeAcl.begin(), fakeAcl.end());

  std::vector<uint8_t> out;
  shim.forwardRealRx(rxStream.data(), 5, [&](const uint8_t *p, size_t n) {
    out.insert(out.end(), p, p + n);
    return n;
  });
  shim.resetSession();  // Must NOT reset rxFramer mid-packet.
  for (size_t i = 5; i < rxStream.size(); ++i) {
    shim.forwardRealRx(rxStream.data() + i, 1, [&](const uint8_t *p, size_t n) {
      out.insert(out.end(), p, p + n);
      return n;
    });
  }
  assert(out.size() == rxStream.size());
  assert(out[25] == 0x8fu);
  assert(std::memcmp(out.data() + 71, fakeAcl.data(), fakeAcl.size()) == 0);
}

static void testLeOwnAddressSanitization()
{
  PianoBtHciShim shim;
  shim.resetController();

  Fifo txIn;
  txIn.push({0x01, 0x0b, 0x20, 0x07, 0x01, 0x10, 0x00, 0x10, 0x00, 0x01, 0x00});  // 0x200b oat[5] 1 -> 0
  txIn.push({0x01, 0x0c, 0x20, 0x02, 0x02, 0x03});                                // 0x200c clamp -> 1, 1
  txIn.push({0x01, 0x41, 0x20, 0x03, 0x03, 0x00, 0x01});                          // 0x2041 oat[0] 3 -> 2

  std::vector<uint8_t> adv2006 = {0x01, 0x06, 0x20, 0x0f};
  adv2006.resize(4 + 15, 0x00);
  adv2006[4 + 5] = 0x01;
  txIn.push(adv2006.data(), adv2006.size());                                      // 0x2006 oat[5] 1 -> 0

  std::vector<uint8_t> conn200d = {0x01, 0x0d, 0x20, 0x19};
  conn200d.resize(4 + 25, 0x00);
  conn200d[4 + 12] = 0x03;
  txIn.push(conn200d.data(), conn200d.size());                                    // 0x200d oat[12] 3 -> 2

  std::vector<uint8_t> extConn2043 = {0x01, 0x43, 0x20, 0x0a};
  extConn2043.resize(4 + 10, 0x00);
  extConn2043[4 + 1] = 0x01;
  txIn.push(extConn2043.data(), extConn2043.size());                              // 0x2043 oat[1] 1 -> 0

  // 0x2036 (hci_cp_le_set_ext_adv_params): own_addr_type is params[10]; tx_power (params[19]) must NOT be modified.
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toHost.empty());
  assert(toCtrl.size() == 6);
  assert(toCtrl[0][4 + 5] == 0x00);
  assert(toCtrl[1][4 + 0] == 0x01 && toCtrl[1][4 + 1] == 0x01);
  assert(toCtrl[2][4 + 0] == 0x02);
  assert(toCtrl[3][4 + 5] == 0x00);
  assert(toCtrl[4][4 + 12] == 0x02);
  assert(toCtrl[5][4 + 1] == 0x00);
  toCtrl.clear();
  const uint8_t enabled[] = {4, 14, 4, 1, 0x0c, 0x20, 0};
  assert(shim.forwardRealRx(enabled, sizeof enabled, [](const uint8_t *, size_t n) { return n; }) == sizeof enabled);
  assert(shim.leScanActive);
  // Retire the direct scan parameters before the later ordinary Reset.
  const uint8_t scanReply[] = {4, 14, 4, 1, 0x41, 0x20, 0x12};
  assert(shim.forwardRealRx(scanReply, sizeof scanReply, [](const uint8_t *, size_t n) { return n; }) == sizeof scanReply);

  // Pre-set 0x2035 before set creation is cached locally with synthetic CC, then replayed after 0x2036 succeeds.
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x02, 0xc1, 0x11, 0x22, 0x33, 0x44, 0xc5});
  std::vector<uint8_t> extAdvSet2 = {0x01, 0x36, 0x20, 0x19};
  extAdvSet2.resize(4 + 25, 0x00);
  extAdvSet2[4 + 0] = 0x02;
  extAdvSet2[4 + 10] = 0x01;  // own_addr_type = random
  extAdvSet2[4 + 19] = 0x03;  // tx_power = +3 dBm (odd bit 0 must stay untouched!)
  txIn.push(extAdvSet2.data(), extAdvSet2.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert((toHost == std::vector<uint8_t>{0x04, 0x0e, 0x04, 0x01, 0x35, 0x20, 0x00}));
  assert(toCtrl.size() == 1);
  assert(toCtrl[0][4 + 10] == 0x01 && toCtrl[0][4 + 19] == 0x03);
  toHost.clear();
  toCtrl.clear();

  // Complete 0x2036 and replayed 0x2035.
  const uint8_t cc2036Ok[8] = {0x04, 0x0e, 0x05, 0x01, 0x36, 0x20, 0x00, 0x05};
  const uint8_t cc2035Ok[7] = {0x04, 0x0e, 0x04, 0x02, 0x35, 0x20, 0x00};
  assert(shim.forwardRealRx(cc2036Ok, sizeof(cc2036Ok), [](const uint8_t *, size_t n) { return n; }) == 8u);
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x35, 0x20, 0x07, 0x02, 0xc1, 0x11, 0x22, 0x33, 0x44, 0xc5}));
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2035Ok, sizeof(cc2035Ok), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == 7u);
  assert((toHost == std::vector<uint8_t>{0x04, 0x0e, 0x05, 0x02, 0x36, 0x20, 0x00, 0x05}));
  toHost.clear();

  std::vector<uint8_t> extAdvSet1 = extAdvSet2;
  extAdvSet1[4 + 0] = 0x01;   // set 1 has no random address yet
  txIn.push(extAdvSet1.data(), extAdvSet1.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1);
  assert(toCtrl[0][4 + 10] == 0x00 && toCtrl[0][4 + 19] == 0x03);
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2036Ok, sizeof(cc2036Ok), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == 8u);
  assert(toHost.size() == 8u);
  toHost.clear();

  // Remove set 2 (0x203c) and confirm Command Complete status=0x00: set 2 now strips
  // params[10] 1 -> 0 while keeping params[19] == 0x03.
  txIn.push({0x01, 0x3c, 0x20, 0x01, 0x02});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1);
  toCtrl.clear();
  const uint8_t cc203cOk[7] = {0x04, 0x0e, 0x04, 0x01, 0x3c, 0x20, 0x00};
  assert(shim.forwardRealRx(cc203cOk, sizeof(cc203cOk), [](const uint8_t *, size_t n) { return n; }) == 7u);
  txIn.push(extAdvSet2.data(), extAdvSet2.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1);
  assert(toCtrl[0][4 + 10] == 0x00 && toCtrl[0][4 + 19] == 0x03);
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2036Ok, sizeof(cc2036Ok), [](const uint8_t *, size_t n) { return n; }) == 8u);

  // Global random address (0x2005) enables random oat; HCI_Reset (0x0c03) clears it.
  txIn.push({0x01, 0x05, 0x20, 0x06, 0xd0, 0x01, 0x02, 0x03, 0x04, 0xd5});
  drainAllTx(shim, txIn, toCtrl, toHost);
  const uint8_t cc2005Ok[] = {4, 0x0e, 4, 1, 5, 0x20, 0};
  assert(shim.forwardRealRx(cc2005Ok, sizeof(cc2005Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  txIn.push({0x01, 0x0b, 0x20, 0x07, 0x01, 0x10, 0x00, 0x10, 0x00, 0x01, 0x00});
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  txIn.push({0x01, 0x0b, 0x20, 0x07, 0x01, 0x10, 0x00, 0x10, 0x00, 0x01, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toHost.empty());
  assert(toCtrl.size() == 4);
  assert(toCtrl[1][4 + 5] == 0x01);
  assert(toCtrl[3][4 + 5] == 0x00);
}

static void testLeRandomAddressCompletion()
{
  PianoBtHciShim shim;
  Fifo in;
  std::vector<std::vector<uint8_t>> tx;
  std::vector<uint8_t> rx;
  auto setRandom = [&](uint8_t low) {
    in.push({1, 5, 0x20, 6, low, 1, 2, 3, 4, 0xd5});
    drainAllTx(shim, in, tx, rx);
  };
  auto reply = [&](const std::vector<uint8_t> &event) {
    rx.clear();
    assert(shim.forwardRealRx(event.data(), event.size(), [&](const uint8_t *p, size_t n) {
      rx.insert(rx.end(), p, p + n);
      return n;
    }) == event.size());
    assert(rx == event);
  };
  auto reconnect = [&](uint8_t expected) {
    std::vector<uint8_t> legacy = {1, 0x0d, 0x20, 25}, extended = {1, 0x43, 0x20, 26};
    legacy.resize(29);
    extended.resize(30);
    legacy[4 + 12] = extended[4 + 1] = 1;
    extended[4 + 9] = 1;
    tx.clear();
    in.push(legacy.data(), legacy.size());
    in.push(extended.data(), extended.size());
    drainAllTx(shim, in, tx, rx);
    assert(tx.size() == 2 && tx[0][4 + 12] == expected && tx[1][4 + 1] == expected);
  };
  const std::vector<uint8_t> ok = {4, 0x0e, 4, 1, 5, 0x20, 0};
  const std::vector<uint8_t> rejected = {4, 0x0e, 4, 1, 5, 0x20, 0x0c};

  setRandom(1);
  setRandom(2);
  reconnect(0);
  reply(rejected);
  reply({4, 0x0f, 4, 0x0c, 1, 5, 0x20});
  reply(ok);  // No outstanding command.
  reconnect(0);

  setRandom(3);
  setRandom(4);
  reply(rejected);
  reply({4, 0x0f, 4, 0, 1, 5, 0x20});
  shim.resetSession();  // The controller still owes a Command Complete.
  reconnect(0);
  reply(ok);
  reconnect(1);
  setRandom(5);
  reply(rejected);
  reconnect(1);  // Failed rotation preserves the last confirmed address.

  setRandom(6);
  in.push({1, 3, 0x0c, 0});
  drainAllTx(shim, in, tx, rx);
  reply(ok);  // Late pre-Reset completion.
  reply({4, 0x0e, 4, 1, 3, 0x0c, 0});
  reconnect(0);

  in.push({1, 5, 0x20, 6, 7, 1, 2, 3, 4, 0xd5});
  assert(shim.pullFrame([&](uint8_t *dst, uint32_t n) { return in.take(dst, n); }) == 1);
  shim.resetSession();  // Staged but never sent.
  reply(ok);
  reconnect(0);
}

static void testOversizedUnknownDropAndA2dpReassembly()
{
  PianoBtHciShim shim;
  shim.resetController();

  // 1. Unknown H4 indicator bytes (0x00, 0x04, 0xff) must be dropped, never forwarded.
  Fifo txIn;
  txIn.push({0x00, 0x04, 0xff, 0x01, 0x03, 0x0c, 0x00});
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x03, 0x0c, 0x00}));
  assert(toHost.empty());

  // 2. Oversized 4000-byte ISO packet (0x05) embedding fake HCI_Reset and fake 0xfc79 commands in its payload,
  // followed by an oversized 3000-byte ACL packet (0x02), followed by a real 1029-byte A2DP ACL packet.
  std::vector<uint8_t> bigIso(5 + 4000, 0xaa);
  bigIso[0] = 0x05;
  bigIso[1] = 0x10;
  bigIso[2] = 0x00;
  bigIso[3] = 0xa0;
  bigIso[4] = 0x0f;  // 4000 bytes LE
  const uint8_t embeddedCmds[] = {0x01, 0x03, 0x0c, 0x00, 0x01, 0x79, 0xfc, 0x00};
  std::memcpy(bigIso.data() + 17, embeddedCmds, sizeof(embeddedCmds));

  std::vector<uint8_t> bigAcl(5 + 3000, 0x55);
  bigAcl[0] = 0x02;
  bigAcl[1] = 0x0b;
  bigAcl[2] = 0x20;
  bigAcl[3] = 0xb8;
  bigAcl[4] = 0x0b;  // 3000 bytes LE
  std::memcpy(bigAcl.data() + 9, embeddedCmds, sizeof(embeddedCmds));

  std::vector<uint8_t> a2dp(5 + 1024);
  a2dp[0] = 0x02;
  a2dp[1] = 0x0b;
  a2dp[2] = 0x20;
  a2dp[3] = 0x00;
  a2dp[4] = 0x04;  // 1024 bytes LE
  for (size_t i = 0; i < 1024; ++i) a2dp[5 + i] = uint8_t((i * 37u + 11u) & 0xffu);

  std::vector<uint8_t> stream;
  stream.insert(stream.end(), bigIso.begin(), bigIso.end());
  stream.insert(stream.end(), bigAcl.begin(), bigAcl.end());
  stream.insert(stream.end(), a2dp.begin(), a2dp.end());

  toCtrl.clear();
  for (size_t off = 0; off < stream.size();) {
    const size_t step = (stream.size() - off) < 23 ? (stream.size() - off) : 23;
    txIn.push(stream.data() + off, step);
    off += step;
    drainAllTx(shim, txIn, toCtrl, toHost);
  }
  assert(toHost.empty());
  assert(shim.vscCount == 0);
  assert(toCtrl.size() == 1);
  assert(toCtrl[0] == a2dp);

  // 3. Partial write before client close is discarded cleanly by resetSession().
  txIn.push({0x01, 0x03});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(shim.txPending());
  shim.resetSession();
  assert(!shim.txPending());
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2);
  assert((toCtrl[1] == std::vector<uint8_t>{0x01, 0x03, 0x0c, 0x00}));
}

static void testCvsdCadence()
{
  PianoBtHciShim shim;
  shim.resetController();
  Fifo in;
  uint64_t now = 100;
  auto rx = [&](std::initializer_list<uint8_t> bytes) {
    assert(shim.forwardRealRx(bytes.begin(), bytes.size(), [](const uint8_t *, size_t n) { return n; }) == bytes.size());
  };
  auto pull = [&] {
    std::vector<uint8_t> sent;
    if (shim.pullFrame([&](uint8_t *p, uint32_t n) { return in.take(p, n); }, now) == 1) {
      sent.assign(shim.txBuf, shim.txBuf + shim.txHave);
      shim.consumeForwarded(now);
    }
    return sent;
  };
  auto connect = [&] { rx({4, 0x2c, 17, 0, 7, 0, 1, 2, 3, 4, 5, 6, 2, 6, 0, 30, 0, 30, 0, 2}); };
  auto tick = [&] { rx({3, 7, 0, 1, 9}); };
  auto voice = [&](uint8_t seq) { in.push({3, 7, 0, 1, seq}); };
  rx({4, 0x0e, 11, 1, 5, 0x10, 0, 0xfd, 3, 60, 8, 0, 4, 0});
  connect();
  for (uint8_t i = 1; i <= 6; ++i) voice(i);
  in.push({2, 8, 0, 1, 0, 0xaa});
  in.push({1, 5, 4, 3, 7, 0, 0x13});
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 1}));
  assert(pull() == std::vector<uint8_t>({2, 8, 0, 1, 0, 0xaa}));
  assert(pull() == std::vector<uint8_t>({1, 5, 4, 3, 7, 0, 0x13}));
  rx({3, 8, 0, 1, 1, 3, 7, 0, 0, 3, 7, 0, 1});
  assert(pull().empty());
  rx({9});
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 4}));
  assert(pull().empty());
  tick();
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 5}));
  assert(shim.replyWaitUs(now) == 40000 && !shim.hasTxWork());
  now += 50000;
  tick();
  assert(pull().empty() && !shim.txPending());
  tick();
  tick();
  voice(7);
  voice(8);
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 7}));
  assert(pull().empty());
  rx({4, 5, 4, 0, 7, 0, 0x13});
  voice(8);
  assert(pull().empty() && !shim.txPending());
  connect();
  assert(pull().empty());
  // Reuse the handle during both a split header and a split payload.
  in.push({3, 7});
  assert(pull().empty());
  rx({4, 5, 4, 0, 7, 0, 0x13});
  connect();
  in.push({0, 1, 98});
  assert(pull().empty());
  in.push({3, 7, 0, 1});
  assert(pull().empty());
  rx({4, 5, 4, 0, 7, 0, 0x13});
  connect();
  in.push({99});
  assert(pull().empty());
  rx({4, 0x2c, 17, 0, 8, 0, 1, 2, 3, 4, 5, 6, 2, 6, 0, 30, 0, 30, 0, 3});
  for (uint8_t i = 1; i <= 6; ++i) voice(i);
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 1}));
  in.push({3, 8, 0, 1, 42});
  assert(pull() == std::vector<uint8_t>({3, 8, 0, 1, 42}));
  rx({3, 8, 0, 1, 9});
  assert(pull().empty());
  tick();
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 4}));
  rx({4, 5, 4, 0, 8, 0, 0x13});
  assert(pull().empty());
  // A second CVSD link has its own startup allowance and receive ticks.
  rx({4, 0x2c, 17, 0, 8, 0, 1, 2, 3, 4, 5, 6, 2, 6, 0, 30, 0, 30, 0, 2});
  in.push({3, 8, 0, 1, 43, 3, 8, 0, 1, 44});
  assert(pull() == std::vector<uint8_t>({3, 8, 0, 1, 43}));
  assert(pull().empty());
  rx({3, 8, 0, 1, 9});
  assert(pull() == std::vector<uint8_t>({3, 8, 0, 1, 44}));
  tick();
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 5}));
  connect();
  voice(9);
  voice(10);
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 9}));
  in.push({1, 3, 0x0c, 0});
  assert(pull() == std::vector<uint8_t>({1, 3, 0x0c, 0}));
  assert(!shim.txPending());
  shim.resetController();
  rx({4, 0x0e, 11, 1, 5, 0x10, 0, 0xfd, 3, 60, 8, 0, 1, 0});
  connect();
  voice(11);
  assert(pull().empty());
  in.push({1, 5, 0x20, 6, 1, 2, 3, 4, 5, 6});
  assert(pull().size() == 10 && !shim.confirmedRandomAddress);
  rx({4, 0x0e, 4, 1, 5, 0x20, 0});
  assert(shim.confirmedRandomAddress);
  tick();
  assert(pull() == std::vector<uint8_t>({3, 7, 0, 1, 11}));
  voice(12);
  assert(pull().empty());
  shim.resetSession();
  assert(!shim.txPending());
  rx({4, 0x2c, 17, 0, 7, 0, 1, 2, 3, 4, 5, 6, 2, 6, 0, 30, 0, 30, 0, 3});
  voice(13);
  voice(14);
  assert(pull().size() == 5 && pull().size() == 5);  // transparent stays outside CVSD pacing
}

static void testHfpScoVscRoutingAndFraming()
{
  PianoBtHciShim shim;
  shim.resetController();

  // 1. Unimplemented Apple/Broadcom VSCs captured on device must stay Unknown HCI Command (0x01),
  // never blindly ACKed as 0x00 (PatchRAM 0xfc2e/0xfc4c/0xfc4e, HW filters 0xfce9/0xfd47, etc.).
  struct LiveVsc { uint16_t op; uint8_t plen; };
  const LiveVsc liveUnknowns[] = {
      {0xfc2eu, 0}, {0xfc4cu, 36}, {0xfc4eu, 4}, {0xff5eu, 4},
      {0xfd3cu, 8}, {0xfce9u, 14}, {0xfce2u, 8}, {0xfd47u, 3},
  };
  Fifo txIn;
  for (const auto &v : liveUnknowns) {
    std::vector<uint8_t> cmd(4 + v.plen, 0x11);
    cmd[0] = 0x01;
    cmd[1] = uint8_t(v.op & 0xffu);
    cmd[2] = uint8_t(v.op >> 8);
    cmd[3] = v.plen;
    txIn.push(cmd.data(), cmd.size());
  }
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.empty());
  assert(toHost.size() == 8u * 7u);
  for (size_t i = 0; i < 8u; ++i) {
    const uint8_t *ev = toHost.data() + i * 7u;
    assert(ev[0] == 0x04 && ev[1] == 0x0e && ev[2] == 0x04 && ev[3] == 0x01);
    assert(ev[4] == uint8_t(liveUnknowns[i].op & 0xffu) && ev[5] == uint8_t(liveUnknowns[i].op >> 8));
    assert(ev[6] == 0x01u);  // Unknown HCI Command
  }

  // 2. Documented Broadcom SCO/WBS VSCs (0xfc1c/0xfc1e/0xfc7e): valid lengths return 0x00, bad lengths return 0x12.
  toHost.clear();
  txIn.push({0x01, 0x1c, 0xfc, 0x05, 0x01, 0x02, 0x00, 0x00, 0x00});  // valid Write_SCO_PCM_INT_Param
  txIn.push({0x01, 0x1c, 0xfc, 0x03, 0x01, 0x02, 0x00});              // bad len -> 0x12
  txIn.push({0x01, 0x1e, 0xfc, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00});  // valid Write_PCM_Data_Format
  txIn.push({0x01, 0x1e, 0xfc, 0x04, 0x00, 0x00, 0x00, 0x00});        // bad len -> 0x12
  txIn.push({0x01, 0x7e, 0xfc, 0x03, 0x01, 0x02, 0x00});              // valid Enable_WBS (mSBC on)
  txIn.push({0x01, 0x7e, 0xfc, 0x00});                                // bad len -> 0x12
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.empty() && toHost.size() == 6u * 7u);
  const uint8_t expSt[6] = {0x00, 0x12, 0x00, 0x12, 0x00, 0x12};
  for (size_t i = 0; i < 6u; ++i) assert(toHost[i * 7u + 6u] == expSt[i]);

  // 3. Enhanced_Setup_Synchronous_Connection (0x043d, 59 B) and Enhanced_Accept (0x043e, 63 B):
  // leave transparent and mixed Audio Test paths untouched.
  std::vector<uint8_t> setup(4 + 59, 0x00);
  setup[0] = 0x01; setup[1] = 0x3d; setup[2] = 0x04; setup[3] = 59;
  setup[4 + 10] = 0x03;  // tx_coding_format.id = Transparent (mSBC)
  setup[4 + 15] = 0x03;  // rx_coding_format.id = Transparent (mSBC)
  setup[4 + 32] = 0x03;  // in_coding_format.id = Transparent
  setup[4 + 37] = 0x03;  // out_coding_format.id = Transparent
  setup[4 + 46] = 0x02; setup[4 + 47] = 0x02;  // PCM data format
  setup[4 + 48] = 0x03; setup[4 + 49] = 0x03;  // PCM MSB pos
  setup[4 + 50] = 0x01; setup[4 + 51] = 0x01;  // in/out_data_path = PCM
  setup[4 + 52] = 0x10; setup[4 + 53] = 0x10;  // transport unit size -> must become 0x00
  setup[4 + 54] = 0x0d; setup[4 + 58] = 0x02;  // max_latency=13 ms, retrans_effort=2 (preserved)

  std::vector<uint8_t> accept(4 + 63, 0x00);
  accept[0] = 0x01; accept[1] = 0x3e; accept[2] = 0x04; accept[3] = 63;
  accept[4 + 14] = 0x02;  // CVSD
  accept[4 + 54] = 0x02; accept[4 + 55] = 0xff;  // in=vendor, out=0xff Audio Test (preserved)
  accept[4 + 56] = 0x08; accept[4 + 57] = 0x08;

  txIn.push(setup.data(), setup.size());
  txIn.push(accept.data(), accept.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2);
  assert(toCtrl[0] == setup && toCtrl[1] == accept);

  // 4. Read_Buffer_Size (0x1005) RX learns SCO MTU (60 B); H4 0x03 TX drops empty/oversized frames cleanly,
  // forwards valid 60 B eSCO frames intact, and RX 0x03 passes through RxFramer without corruption.
  const uint8_t bufSizeEv[14] = {
      0x04, 0x0e, 0x0b, 0x01, 0x05, 0x10, 0x00,
      0xfd, 0x03,  // ACL len = 1021
      60u,         // SCO MTU = 60 bytes
      0x08, 0x00,  // ACL pkts = 8
      0x08, 0x00,  // SCO pkts = 8
  };
  std::vector<uint8_t> rxOut;
  shim.forwardRealRx(bufSizeEv, sizeof(bufSizeEv), [&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert(shim.scoMtu == 60u && rxOut.size() == sizeof(bufSizeEv));

  std::vector<uint8_t> scoEmpty = {0x03, 0x01, 0x00, 0x00};
  std::vector<uint8_t> scoTooBig(4 + 61, 0xee);
  scoTooBig[0] = 0x03; scoTooBig[1] = 0x01; scoTooBig[2] = 0x00; scoTooBig[3] = 61;
  std::vector<uint8_t> scoValid(4 + 60, 0x5a);
  scoValid[0] = 0x03; scoValid[1] = 0x01; scoValid[2] = 0x00; scoValid[3] = 60;
  toCtrl.clear();
  txIn.push(scoEmpty.data(), scoEmpty.size());
  txIn.push(scoTooBig.data(), scoTooBig.size());
  txIn.push(scoValid.data(), scoValid.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && toCtrl[0] == scoValid);

  // RX H4 SCO 0x03 frame passes cleanly byte-by-byte through RxFramer.
  rxOut.clear();
  for (uint8_t b : scoValid) {
    shim.forwardRealRx(&b, 1, [&](const uint8_t *p, size_t n) { rxOut.push_back(*p); return n; });
  }
  assert(rxOut == scoValid);

  // HCI_Reset clears learned scoMtu.
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(shim.scoMtu == 0u);
}

// The 0x0428 and 0x0429 macOS sends for a headset's voice link, as the controller gets them, and the answers.
static void testVoiceLinkCommands()
{
  PianoBtHciShim shim;
  shim.resetController();
  Fifo txIn;
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  const auto setup = [](uint8_t handle, uint8_t voice) {
    return std::vector<uint8_t>{0x01, 0x28, 0x04, 0x11, handle, 0x00, 0x40, 0x1f, 0, 0, 0x40, 0x1f, 0, 0,
                                0x0d, 0x00, voice, 0x00, 0x02, 0x88, 0x03};
  };
  // hci_cp_enhanced_setup_sync_conn: AIR and HOST coding, the host's bandwidth.
  const auto enhanced = [](uint8_t handle, uint8_t air, uint8_t host, uint16_t bandwidth) {
    const uint8_t lo = uint8_t(bandwidth & 0xff), hi = uint8_t(bandwidth >> 8);
    return std::vector<uint8_t>{0x01, 0x3d, 0x04, 0x3b, handle, 0x00,
                                0x40, 0x1f, 0, 0, 0x40, 0x1f, 0, 0,          // 8000 B/s on the air, both ways
                                air, 0, 0, 0, 0, air, 0, 0, 0, 0,
                                60, 0, 60, 0,
                                lo, hi, 0, 0, lo, hi, 0, 0,
                                host, 0, 0, 0, 0, host, 0, 0, 0, 0,
                                16, 0, 16, 0,
                                2, 2, 0, 0,
                                0, 0, 0, 0,                                  // HCI data path, no transport unit
                                0x0d, 0x00, 0x88, 0x03, 0x02};
  };
  const auto send = [&](const std::vector<uint8_t> &cmd) {
    toCtrl.clear();
    toHost.clear();
    txIn.push(cmd.data(), cmd.size());
    drainAllTx(shim, txIn, toCtrl, toHost);
    return toCtrl.size() == 1u ? toCtrl[0] : std::vector<uint8_t>{};
  };
  const auto wbs = [&](uint8_t enable, uint8_t handle) {
    assert(send({0x01, 0xd0, 0xfd, 0x05, 0x07, 0x04, enable, handle, 0x00}).empty() && toCtrl.empty());
    assert((toHost == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x00, 0x07, 0x04}));
  };

  // The peers differ only in the last byte of the BD_ADDR on the wire.
  const uint8_t peerA = 0x11, peerB = 0x12, other = 0x13;
  const auto connect = [&](uint8_t handle, uint8_t peer, uint8_t status = 0, uint8_t type = 1) {
    const uint8_t event[] = {0x04, 0x03, 0x0b, status, handle, 0, 0x16, 0x15, 0x14, 0x13, 0x12, peer, type, 0};
    // Split Connection Complete inside the address.
    const auto take = [](const uint8_t *, size_t n) { return n; };
    assert(shim.forwardRealRx(event, 9, take) == 9);
    assert(shim.forwardRealRx(event + 9, sizeof(event) - 9, take) == sizeof(event) - 9);
  };
  connect(3, peerA);
  connect(4, peerB);

  // CVSD, or transparent for 0x0063, until macOS enables wide-band speech on the link; then mSBC there and only there.
  assert(send(setup(0x03, 0x60)) == enhanced(0x03, 0x02, 0x04, 16000));
  assert(send(setup(0x03, 0x63)) == enhanced(0x03, 0x03, 0x03, 8000));
  for (unsigned offset : {6u, 10u, 16u}) {
    auto unsupported = setup(3, 0x60);
    ++unsupported[offset];
    assert(send(unsupported) == unsupported);
  }
  for (bool accept : {false, true}) {
    auto expected = enhanced(3, 2, 4, 16000);
    if (accept) {
      expected.insert(expected.begin() + 4, 4, 0);
      expected[1] = 0x3e;
      expected[3] = 63;
    }
    const unsigned start = accept ? 8 : 4;
    auto pcm = expected;
    pcm[start + 50] = pcm[start + 51] = 1;
    pcm[start + 52] = pcm[start + 53] = 16;
    assert(send(pcm) == expected);
    for (unsigned offset : {2u, 6u, 10u, 15u, 24u, 28u, 32u, 37u, 42u, 44u}) {
      auto unsupported = pcm;
      ++unsupported[start + offset];
      assert(send(unsupported) == unsupported);
    }
  }
  wbs(1, 0x03);
  assert(send(setup(0x03, 0x60)) == enhanced(0x03, 0x05, 0x04, 32000));
  assert(send(setup(0x03, 0x63)) == enhanced(0x03, 0x05, 0x04, 32000));
  assert(send(setup(0x04, 0x60)) == enhanced(0x04, 0x02, 0x04, 16000));
  assert(send(setup(0x04, 0x63)) == enhanced(0x04, 0x03, 0x03, 8000));
  wbs(0, 0x04);
  assert(send(setup(0x03, 0x63)) == enhanced(0x03, 0x05, 0x04, 32000));
  // The same through the Broadcom command, which bluetoothd uses once it has read the chip's version.
  assert(send({0x01, 0x02, 0xfd, 0x05, 0x00, 0x02, 0x00, 0x03, 0x00}).empty() && toCtrl.empty());
  assert((toHost == std::vector<uint8_t>{0x04, 0x0e, 0x04, 0x01, 0x02, 0xfd, 0x00}));
  assert(send(setup(0x03, 0x60)) == enhanced(0x03, 0x02, 0x04, 16000));
  assert(send(setup(0x03, 0x63)) == enhanced(0x03, 0x03, 0x03, 8000));
  assert(send({0x01, 0x02, 0xfd, 0x05, 0x01, 0x02, 0x00, 0x03, 0x00}).empty() && toCtrl.empty());
  assert(send(setup(0x03, 0x60)) == enhanced(0x03, 0x05, 0x04, 32000));
  assert(send(setup(0x03, 0x63)) == enhanced(0x03, 0x05, 0x04, 32000));
  // A-law on the air has no enhanced equivalent here; a malformed command is the controller's to refuse.
  assert(send(setup(0x03, 0x62)) == setup(0x03, 0x62));
  assert((send({0x01, 0x28, 0x04, 0x02, 0x03, 0x00}) == std::vector<uint8_t>{0x01, 0x28, 0x04, 0x02, 0x03, 0x00}));

  // The headset opens the link: the same fields after its address instead of the handle.
  // It names no handle, and macOS accepts mSBC with air coding 0: 0x0063 is a codec of the host.
  const auto makeAccept = [](uint8_t peer, std::vector<uint8_t> cmd) {
    const std::vector<uint8_t> address = {0x16, 0x15, 0x14, 0x13, 0x12, peer};
    ++cmd[1];
    cmd[3] = uint8_t(cmd[3] + 4u);
    cmd.erase(cmd.begin() + 4, cmd.begin() + 6);
    cmd.insert(cmd.begin() + 4, address.begin(), address.end());
    return cmd;
  };
  const auto acceptVoice = [&](uint8_t peer, bool wideBand) {
    const auto expected = wideBand ? enhanced(0, 0x05, 0x04, 32000) : enhanced(0, 0x02, 0x04, 16000);
    assert(send(makeAccept(peer, setup(0, 0x60))) == makeAccept(peer, expected));
  };
  acceptVoice(peerA, true);
  acceptVoice(peerB, false);
  acceptVoice(other, false);
  wbs(1, 4);
  acceptVoice(peerA, true);
  acceptVoice(peerB, true);
  wbs(0, 4);
  acceptVoice(peerB, false);
  acceptVoice(peerA, true);
  assert(send(makeAccept(peerA, setup(0x03, 0x63))) == makeAccept(peerA, enhanced(0x03, 0x03, 0x03, 8000)));

  // The Command Status comes back under the host's opcode, whole or byte by byte; another opcode's stays.
  const std::vector<std::vector<uint8_t>> controller = {{0x04, 0x0f, 0x04, 0x00, 0x01, 0x3d, 0x04},
                                                        {0x04, 0x0f, 0x04, 0x12, 0x01, 0x3e, 0x04},
                                                        {0x04, 0x0f, 0x04, 0x01, 0x01, 0x3d, 0x20},
                                                        {0x04, 0x0e, 0x04, 0x01, 0x3d, 0x04, 0x00}};
  std::vector<uint8_t> stream, expected;
  for (const auto &ev : controller) stream.insert(stream.end(), ev.begin(), ev.end());
  expected = stream;
  expected[5] = 0x28;
  expected[12] = 0x29;
  for (size_t step : {stream.size(), size_t(1)}) {
    if (step == 1u) {
      send(setup(0x03, 0x63));
      send(makeAccept(peerA, setup(0x03, 0x60)));
    }
    std::vector<uint8_t> out, held;   // held: what the shim left in the receive buffer
    for (size_t at = 0; at < stream.size(); at += step) {
      held.insert(held.end(), stream.begin() + long(at), stream.begin() + long(at + step));
      const size_t took = shim.forwardRealRx(held.data(), held.size(), [&](const uint8_t *p, size_t n) {
        out.insert(out.end(), p, p + n);
        return n;
      });
      held.erase(held.begin(), held.begin() + long(took));
      assert(held.size() <= 1u);
    }
    assert(out == expected && held.empty());
  }

  // An already enhanced command keeps its own status opcode.
  send(enhanced(0x03, 0x05, 0x04, 32000));
  std::vector<uint8_t> direct;
  shim.forwardRealRx(controller[0].data(), controller[0].size(), [&](const uint8_t *p, size_t n) {
    direct.insert(direct.end(), p, p + n);
    return n;
  });
  assert(direct == controller[0]);

  // A failed connection and a SCO completion cannot replace the active ACL.
  connect(3, other, 0x04);
  connect(5, peerA, 0, 0);
  acceptVoice(peerA, true);
  wbs(1, 4);
  // Disconnecting A clears only its slot. Reusing handle 3 starts with WBS off.
  const uint8_t gone[7] = {0x04, 0x05, 0x04, 0x00, 0x03, 0x00, 0x13};
  shim.forwardRealRx(gone, sizeof(gone), [](const uint8_t *, size_t n) { return n; });
  acceptVoice(peerA, false);
  acceptVoice(peerB, true);
  connect(3, other);
  acceptVoice(other, false);
  assert(send(setup(0x03, 0x60)) == enhanced(0x03, 0x02, 0x04, 16000));
  assert(send(setup(0x03, 0x63)) == enhanced(0x03, 0x03, 0x03, 8000));
  wbs(1, 3);
  acceptVoice(other, true);
  acceptVoice(peerA, false);
  send({0x01, 0x03, 0x0c, 0x00});   // HCI_Reset
  acceptVoice(peerB, false);
  acceptVoice(other, false);
}

static void testLeAclPacketBoundarySanitization()
{
  PianoBtHciShim shim;
  shim.resetController();

  // 1. Register LE handle 0x0040 via LE Connection Complete (0x3e/0x01) delivered 1 byte at a time
  //    with backpressure (deliver returns 0 first, then 1) to ensure trial pass never corrupts tracking.
  const uint8_t leConnEv[] = {
      0x04, 0x3e, 0x13, 0x01, 0x00, 0x40, 0x00, 0x00,
      0x00, 1, 2, 3, 4, 5, 6, 0x18, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00,
  };
  std::vector<uint8_t> rxOut;
  size_t off = 0;
  bool stallOnce = true;
  while (off < sizeof(leConnEv)) {
    const size_t took = shim.forwardRealRx(leConnEv + off, sizeof(leConnEv) - off, [&](const uint8_t *p, size_t n) {
      if (stallOnce) {
        stallOnce = false;
        return size_t(0);
      }
      const size_t take = n > 0 ? 1u : 0u;
      rxOut.insert(rxOut.end(), p, p + take);
      return take;
    });
    off += took;
  }
  assert(rxOut.size() == sizeof(leConnEv));
  assert(shim.isLeHandle(0x0040u));

  // Also register LE handle 0x0142 via LE Enhanced Connection Complete v1 (0x3e/0x0a)
  // and verify failed LE Connection Complete (status 0x02) does NOT register handle 0x0099.
  const uint8_t leEnhConnEv[] = {
      0x04, 0x3e, 0x1f, 0x0a, 0x00, 0x42, 0x01, 0x00,
      0x00, 1, 2, 3, 4, 5, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x18, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00,
  };
  const uint8_t leFailEv[] = {
      0x04, 0x3e, 0x13, 0x01, 0x02, 0x99, 0x00, 0x00,
      0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  };
  const uint8_t brConnEv[] = {
      0x04, 0x03, 0x0b, 0x00, 0x0c, 0x00, 1, 2, 3, 4, 5, 6, 0x01, 0x00,
  };
  auto feedRx = [&](const uint8_t *ev, size_t len) {
    shim.forwardRealRx(ev, len, [&](const uint8_t *, size_t n) { return n; });
  };
  feedRx(leEnhConnEv, sizeof(leEnhConnEv));
  feedRx(leFailEv, sizeof(leFailEv));
  feedRx(brConnEv, sizeof(brConnEv));
  assert(shim.isLeHandle(0x0142u));
  assert(!shim.isLeHandle(0x0099u));
  assert(!shim.isLeHandle(0x000cu));

  // 2. ATT Exchange MTU Request (MTU 185 and MTU 293) on LE handles with PB=0b10 (0x20) must be rewritten to PB=0b00 (0x00).
  //    Continuation PB=0b01 (0x10) on LE and PB=0b10 on Classic BR/EDR 0x000c must stay untouched.
  Fifo txIn;
  txIn.push({0x02, 0x40, 0x20, 0x07, 0x00, 0x03, 0x00, 0x04, 0x00, 0x02, 0xb9, 0x00});  // LE 0x0040 PB=0b10 -> 0b00
  txIn.push({0x02, 0x42, 0x21, 0x07, 0x00, 0x03, 0x00, 0x04, 0x00, 0x02, 0x25, 0x01});  // LE 0x0142 PB=0b10 -> 0b00
  txIn.push({0x02, 0x40, 0x10, 0x02, 0x00, 0xaa, 0xbb});                                // LE 0x0040 PB=0b01 kept
  txIn.push({0x02, 0x0c, 0x20, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00});                    // BR/EDR 0x000c PB=0b10 kept

  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 4u && toHost.empty());
  assert(shim.leAclPbFixed == 2u);
  assert(toCtrl[0][2] == 0x00u);
  assert(toCtrl[1][2] == 0x01u);
  assert(toCtrl[2][2] == 0x10u);
  assert(toCtrl[3][2] == 0x20u);

  // 3. Full 2064-byte ACL RX frame (2069 wire bytes == kMaxRxFrameBytes) stays framed, while an oversized
  //    RX 0x02 glitch resets rxFramer instead of swallowing subsequent LE Connection Complete (0x3e/0x29).
  std::vector<uint8_t> maxAcl(5u + PianoBtHciShim::kTxBufBytes, 0x77u);
  maxAcl[0] = 0x02u;
  maxAcl[1] = 0x40u;
  maxAcl[2] = 0x20u;
  maxAcl[3] = uint8_t(PianoBtHciShim::kTxBufBytes & 0xffu);
  maxAcl[4] = uint8_t(PianoBtHciShim::kTxBufBytes >> 8);
  feedRx(maxAcl.data(), maxAcl.size());
  assert(shim.rxFramer.pos == 0u);

  const uint8_t badAcl[] = {0x02, 0x40, 0x20, 0xff, 0xff};
  const uint8_t leEnhV2Ev[] = {
      0x04, 0x3e, 0x1f, 0x29, 0x00, 0x55, 0x00, 0x00,
      0x00, 1, 2, 3, 4, 5, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x18, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00,
  };
  feedRx(badAcl, sizeof(badAcl));
  feedRx(leEnhV2Ev, sizeof(leEnhV2Ev));
  assert(shim.isLeHandle(0x0055u));

  // Synchronous_Connection_Complete (0x2c) clears an LE handle if the numeric handle ID is reused by eSCO.
  const uint8_t syncConnEv[] = {
      0x04, 0x2c, 0x11, 0x00, 0x55, 0x00, 1, 2, 3, 4, 5, 6, 0x02, 0x01, 0x00, 0x3c, 0x00, 0x3c, 0x00, 0x00,
  };
  feedRx(syncConnEv, sizeof(syncConnEv));
  assert(!shim.isLeHandle(0x0055u));

  // 4. Disconnection Complete (0x05) removes LE handle 0x0040; HCI_Reset (0x0c03) clears remaining handles.
  const uint8_t discEv[] = {0x04, 0x05, 0x04, 0x00, 0x40, 0x00, 0x16};
  feedRx(discEv, sizeof(discEv));
  assert(!shim.isLeHandle(0x0040u));
  assert(shim.isLeHandle(0x0142u));
  txIn.push({0x02, 0x40, 0x20, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00});  // disconnected handle untouched
  txIn.push({0x01, 0x03, 0x0c, 0x00});                                // HCI_Reset clears all LE handles
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 6u);
  assert(toCtrl[4][2] == 0x20u);
  assert(shim.leHandleCount == 0u);
}

static void testLeEventMaskAndLinkReadySynthesis()
{
  PianoBtHciShim shim;
  shim.resetController();

  // 1. WCN7860 0x2003 features: DLE (feat0 & 0x20), 2M PHY (feat1 & 0x01), leFeatures[5] = 0x65 (PAwR bits 43..44 = 0).
  const uint8_t wcnLeFeatEv[15] = {
      0x04, 0x0e, 0x0c, 0x01, 0x03, 0x20, 0x00,
      0x3f, 0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00,
  };
  shim.forwardRealRx(wcnLeFeatEv, sizeof(wcnLeFeatEv), [](const uint8_t *, size_t n) { return n; });
  assert(shim.hasLeFeatures && shim.leFeatures[5] == 0x65u);

  // macOS bluetoothd LE_Set_Event_Mask with bit 40 (params[5] & 0x01 = 0x01): bit 40 stripped, ready bits 0x40/0x08 added.
  Fifo txIn;
  txIn.push({0x01, 0x01, 0x20, 0x08, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00});
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0][4 + 5] & 0x01u) == 0u);
  assert((toCtrl[0][4 + 0] & 0x40u) != 0u);
  assert((toCtrl[0][4 + 1] & 0x08u) != 0u);
  assert(shim.leMaskPatched == 1u);

  // Controller with PAwR support (leFeatures[5] = 0x6d, bit 43 set) keeps bit 40 intact.
  const uint8_t pawrLeFeatEv[15] = {
      0x04, 0x0e, 0x0c, 0x01, 0x03, 0x20, 0x00,
      0x3f, 0x01, 0x00, 0x00, 0x00, 0x6d, 0x00, 0x00,
  };
  shim.forwardRealRx(pawrLeFeatEv, sizeof(pawrLeFeatEv), [](const uint8_t *, size_t n) { return n; });
  txIn.push({0x01, 0x01, 0x20, 0x08, 0x5f, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2u && (toCtrl[1][4 + 5] & 0x01u) == 0x01u);

  // HCI_Reset clears learned local LE features; restore WCN7860 0x2003 features afterward.
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(!shim.hasLeFeatures);
  shim.forwardRealRx(wcnLeFeatEv, sizeof(wcnLeFeatEv), [](const uint8_t *, size_t n) { return n; });

  // 2. Passive BLE 5.0 peer (0x3e/0x04 with feat0=0x20, feat1=0x01) followed back-to-back by 0x02 ACL RX:
  //    forwardRealRx must break at the 0x3e/0x04 boundary so synthetic 0x3e/0x07 & 0x3e/0x0c drain FIRST.
  const uint8_t conn40[] = {
      0x04, 0x3e, 0x13, 0x01, 0x00, 0x40, 0x00, 0x00,
      0x00, 1, 2, 3, 4, 5, 6, 0x18, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00,
  };
  shim.forwardRealRx(conn40, sizeof(conn40), [](const uint8_t *, size_t n) { return n; });

  std::vector<uint8_t> combined = {
      0x04, 0x3e, 0x0c, 0x04, 0x00, 0x40, 0x00,
      0x20, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // remote DLE + 2M PHY
      0x02, 0x40, 0x20, 0x07, 0x00, 0x03, 0x00, 0x04, 0x00, 0x02, 0x17, 0x00,
  };
  std::vector<uint8_t> streamOut;
  size_t off = 0;
  auto pushOut = [&](const uint8_t *p, size_t n) {
    streamOut.insert(streamOut.end(), p, p + n);
    return n;
  };
  off += shim.forwardRealRx(combined.data() + off, combined.size() - off, pushOut);
  assert(off == 15u);              // stopped cleanly right after 0x3e/0x04
  assert(shim.rxAvailable() == 23u);  // 14 B (0x3e/0x07) + 9 B (0x3e/0x0c) queued
  shim.drainRx(pushOut);
  assert(shim.rxAvailable() == 0u);
  off += shim.forwardRealRx(combined.data() + off, combined.size() - off, pushOut);
  assert(off == combined.size());
  // Order in streamOut: [0..15) 0x3e/0x04, [15..29) 0x3e/0x07, [29..38) 0x3e/0x0c, [38..50) 0x02 ACL RX.
  assert(streamOut.size() == 15u + 14u + 9u + 12u);
  assert(streamOut[15] == 0x04u && streamOut[16] == 0x3eu && streamOut[18] == 0x07u);
  assert(streamOut[29] == 0x04u && streamOut[30] == 0x3eu && streamOut[32] == 0x0cu);
  assert(streamOut[38] == 0x02u);

  // No duplicates when a second 0x3e/0x04 arrives for 0x0040, or when controller already sent 0x3e/0x07+0x0c before 0x3e/0x04.
  const uint8_t remFeat40[] = {
      0x04, 0x3e, 0x0c, 0x04, 0x00, 0x40, 0x00, 0x20, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  shim.forwardRealRx(remFeat40, sizeof(remFeat40), pushOut);
  assert(shim.rxAvailable() == 0u);

  const uint8_t conn41[] = {
      0x04, 0x3e, 0x13, 0x01, 0x00, 0x41, 0x00, 0x00,
      0x00, 3, 2, 3, 4, 5, 6, 0x18, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00,
  };
  const uint8_t realLen41[14] = {0x04, 0x3e, 0x0b, 0x07, 0x41, 0x00, 0xfb, 0x00, 0x48, 0x08, 0xfb, 0x00, 0x48, 0x08};
  const uint8_t realPhy41[9] = {0x04, 0x3e, 0x06, 0x0c, 0x00, 0x41, 0x00, 0x02, 0x02};
  const uint8_t remFeat41[] = {
      0x04, 0x3e, 0x0c, 0x04, 0x00, 0x41, 0x00, 0x20, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  shim.forwardRealRx(conn41, sizeof(conn41), pushOut);
  shim.forwardRealRx(realLen41, sizeof(realLen41), pushOut);
  shim.forwardRealRx(realPhy41, sizeof(realPhy41), pushOut);
  shim.forwardRealRx(remFeat41, sizeof(remFeat41), pushOut);
  assert(shim.rxAvailable() == 0u);

  // BLE 4.0 peer (remote feat0=0x01, feat1=0x00) produces zero synthesized ready events.
  const uint8_t conn42[] = {
      0x04, 0x3e, 0x13, 0x01, 0x00, 0x42, 0x00, 0x00,
      0x00, 2, 2, 3, 4, 5, 6, 0x18, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00,
  };
  const uint8_t ble40Combined[] = {
      0x04, 0x3e, 0x0c, 0x04, 0x00, 0x42, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x02, 0x42, 0x20, 0x02, 0x00, 0xaa, 0xbb,
  };
  shim.forwardRealRx(conn42, sizeof(conn42), pushOut);
  size_t off42 = shim.forwardRealRx(ble40Combined, sizeof(ble40Combined), pushOut);
  assert(off42 == sizeof(ble40Combined) && shim.rxAvailable() == 0u);

  // VSC queued while a real RX frame is mid-flight stops forwardRealRx at the frame boundary.
  const uint8_t part1[] = {0x04, 0x0e, 0x04, 0x01};
  const uint8_t restAndNext[] = {0x03, 0x0c, 0x00, 0x04, 0x0f, 0x04, 0x00, 0x01, 0x01, 0x04};
  const uint8_t vscEv[] = {0x04, 0x0e, 0x04, 0x01, 0x01, 0xfc, 0x00};
  streamOut.clear();
  assert(shim.forwardRealRx(part1, sizeof(part1), pushOut) == sizeof(part1));
  assert(shim.replyHoldLen == sizeof(part1) && streamOut.empty());
  assert(shim.enqueueRx(vscEv, sizeof(vscEv)));
  const size_t stoppedAt = shim.forwardRealRx(restAndNext, sizeof(restAndNext), pushOut);
  assert(stoppedAt == 3u && shim.rxFramer.pos == 0u);
  shim.drainRx(pushOut);
  assert(shim.rxAvailable() == 0u);
  assert(shim.forwardRealRx(restAndNext + stoppedAt, sizeof(restAndNext) - stoppedAt, pushOut) ==
         sizeof(restAndNext) - stoppedAt);
  assert(streamOut.size() == 7u + sizeof(vscEv) + 7u);
  assert(streamOut[7] == 0x04u && streamOut[11] == 0x01u && streamOut[12] == 0xfcu);
}

static void testPlacementNewAndPassiveBle50()
{
  // Poison raw storage with 0xa5 before placement ::new to verify value-initialization clears
  // every member (including cumulative counters untouched by resetController()) without relying
  // on pre-zeroed memory, then verify passive BLE 5.0 0x3e/0x07 (DLE-only) and 0x3e/0x0c (2M PHY).
  alignas(PianoBtHciShim) uint8_t storage[sizeof(PianoBtHciShim)];
  std::memset(storage, 0xa5, sizeof(storage));
  PianoBtHciShim *shim = ::new (static_cast<void *>(storage)) PianoBtHciShim();

  assert(!shim->txPending() && shim->rxAvailable() == 0u);
  assert(shim->rxFramer.pos == 0u && shim->rxFramer.total == 0u);
  assert(!shim->sawLeMaskThisFrame && !shim->hasRandomAddress && !shim->hasLeFeatures);
  assert(shim->scoMtu == 0u && shim->advSetRandomMask == 0u && shim->leHandleCount == 0u);
  assert(shim->leMaskCount == 0u && shim->leMaskPatched == 0u && shim->vscCount == 0u && shim->leAclPbFixed == 0u);
  shim->resetController();

  const uint8_t wcnLeFeatEv[15] = {
      0x04, 0x0e, 0x0c, 0x01, 0x03, 0x20, 0x00,
      0x3f, 0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00,
  };
  shim->forwardRealRx(wcnLeFeatEv, sizeof(wcnLeFeatEv), [](const uint8_t *, size_t n) { return n; });

  // Passive BLE 5.0 peer with DLE=1, 2M PHY=0 (e.g. BLE HID keyboard): emits only 0x3e/0x07 (14 B).
  const uint8_t enhConn02[] = {
      0x04, 0x3e, 0x1f, 0x0a, 0x00, 0x02, 0x00, 0x00,
      0x00, 1, 2, 3, 4, 5, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0c, 0x00, 0x00, 0x00, 0x24, 0x00, 0x00,
  };
  const uint8_t remFeat02[] = {
      0x04, 0x3e, 0x0c, 0x04, 0x00, 0x02, 0x00,
      0x7d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const std::vector<uint8_t> expDle02 = {
      0x04, 0x3e, 0x0b, 0x07, 0x02, 0x00, 0x1b, 0x00, 0x48, 0x01, 0x1b, 0x00, 0x48, 0x01,
  };
  std::vector<uint8_t> out;
  auto pushOut = [&](const uint8_t *p, size_t n) {
    out.insert(out.end(), p, p + n);
    return n;
  };
  shim->forwardRealRx(enhConn02, sizeof(enhConn02), pushOut);
  assert(shim->isLeHandle(0x0002u));
  out.clear();
  assert(shim->forwardRealRx(remFeat02, sizeof(remFeat02), pushOut) == sizeof(remFeat02));
  assert(shim->rxAvailable() == expDle02.size());
  shim->drainRx(pushOut);
  assert(out.size() == sizeof(remFeat02) + expDle02.size());
  assert(std::vector<uint8_t>(out.begin() + sizeof(remFeat02), out.end()) == expDle02);

  // Passive BLE 5.0 peer with DLE=1 and 2M PHY=1: emits both 0x3e/0x07 (14 B) and 0x3e/0x0c (9 B).
  const uint8_t enhConn03[] = {
      0x04, 0x3e, 0x1f, 0x0a, 0x00, 0x03, 0x00, 0x00,
      0x00, 2, 2, 3, 4, 5, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0c, 0x00, 0x00, 0x00, 0x24, 0x00, 0x00,
  };
  const uint8_t remFeat03[] = {
      0x04, 0x3e, 0x0c, 0x04, 0x00, 0x03, 0x00,
      0x7d, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const std::vector<uint8_t> expDle03 = {
      0x04, 0x3e, 0x0b, 0x07, 0x03, 0x00, 0x1b, 0x00, 0x48, 0x01, 0x1b, 0x00, 0x48, 0x01,
  };
  const std::vector<uint8_t> expPhy03 = {
      0x04, 0x3e, 0x06, 0x0c, 0x00, 0x03, 0x00, 0x01, 0x01,
  };
  shim->forwardRealRx(enhConn03, sizeof(enhConn03), pushOut);
  assert(shim->isLeHandle(0x0003u));
  out.clear();
  assert(shim->forwardRealRx(remFeat03, sizeof(remFeat03), pushOut) == sizeof(remFeat03));
  assert(shim->rxAvailable() == expDle03.size() + expPhy03.size());
  shim->drainRx(pushOut);
  assert(out.size() == sizeof(remFeat03) + expDle03.size() + expPhy03.size());
  assert(std::vector<uint8_t>(out.begin() + sizeof(remFeat03),
                              out.begin() + sizeof(remFeat03) + expDle03.size()) == expDle03);
  assert(std::vector<uint8_t>(out.begin() + sizeof(remFeat03) + expDle03.size(), out.end()) == expPhy03);

  shim->~PianoBtHciShim();
}

static void testSrsAtomicScanTranslation()
{
  PianoBtHciShim shim;
  shim.resetController();

  // Teach WCN7860 local LE features (including Extended Advertising bit 12 = feat[1] & 0x10).
  const uint8_t wcnFeat[15] = {
      0x04, 0x0e, 0x0c, 0x01, 0x03, 0x20, 0x00,
      0xff, 0xf9, 0x01, 0xff, 0xbe, 0x65, 0x00, 0x00,
  };
  shim.forwardRealRx(wcnFeat, sizeof(wcnFeat), [](const uint8_t *, size_t n) { return n; });

  // 1. 0x2001 LE_Set_Event_Mask with Advertising Report (bit 1) auto-enables Extended Adv Report (bit 12).
  Fifo txIn;
  txIn.push({0x01, 0x01, 0x20, 0x08, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00});
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0][4 + 1] & 0x10u) == 0x10u);  // bit 12 enabled for 0x3e/0x0d
  assert((toCtrl[0][4 + 5] & 0x01u) == 0x00u);  // bit 40 stripped
  toCtrl.clear();

  // 2. Cold start SRS _SRS_LESetScanEnable (enable=1, fdup=1, passive=0, oat=1 [random, stripped since no rand addr],
  //    fpol=0, interval=0x01e0 (300ms), window=0x0030 (30ms)), followed by a queued HCI_NOP (held until scan finishes).
  txIn.push({0x01, 0xd0, 0xfd, 0x0b, 0x04, 0x01, 0x01, 0x01, 0x00, 0x01, 0x00, 0xe0, 0x01, 0x30, 0x00});
  txIn.push({0x01, 0x01, 0x10, 0x00});  // queued host command must wait while scanTrans != Idle
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  // Step 1: 0x2041 LE_Set_Extended_Scan_Parameters (oat stripped 1 -> 0, LE 1M PHY = 0x01)
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x41, 0x20, 0x08, 0x00, 0x00, 0x01, 0x00, 0xe0, 0x01, 0x30, 0x00}));
  assert(shim.txPending());
  toCtrl.clear();
  assert(txIn.pos < txIn.bytes.size() && !shim.hasTxWork(true));

  // Feed an interleaved unrelated Command Complete (0x0c01), an Extended Adv Report (0x3e/0x0d),
  // an ACL packet, AND the 0x2041 Command Complete — split 1 byte at a time with 1-byte deliver backpressure!
  const std::vector<uint8_t> rxBurst = {
      0x04, 0x0e, 0x04, 0x01, 0x01, 0x0c, 0x00,                          // unrelated CC (must pass through)
      0x04, 0x3e, 0x05, 0x0d, 0x01, 0x13, 0x00, 0x00,                    // ExtAdvReport (must pass through)
      0x02, 0x40, 0x20, 0x02, 0x00, 0xaa, 0xbb,                          // ACL RX (must pass through)
      0x04, 0x0e, 0x04, 0x01, 0x41, 0x20, 0x00,                          // 0x2041 CC (must be suppressed!)
  };
  std::vector<uint8_t> rxOut;
  size_t pos = 0;
  while (pos < rxBurst.size()) {
    const size_t took = shim.forwardRealRx(rxBurst.data() + pos, 1, [&](const uint8_t *p, size_t n) -> size_t {
      if (n == 0) return 0;
      rxOut.push_back(p[0]);
      return 1;  // 1-byte short write stress test
    });
    pos += took;
    // If drainHeldRx paused on short write, call again with remaining bytes
    if (took == 0) {
      (void)shim.forwardRealRx(rxBurst.data() + pos, rxBurst.size() - pos, [&](const uint8_t *p, size_t n) -> size_t {
        if (n == 0) return 0;
        rxOut.push_back(p[0]);
        return 1;
      });
    }
  }
  assert(rxOut.size() == 7u + 8u + 7u);  // all 3 unrelated packets intact, 0x2041 CC suppressed
  assert(std::memcmp(rxOut.data(), rxBurst.data(), rxOut.size()) == 0);
  assert(shim.rxAvailable() == 0u);  // not done yet; 0x2042 staged
  assert(txIn.pos < txIn.bytes.size() && shim.hasTxWork());

  // Step 2: pullFrame emits staged 0x2042 (enable=1, fdup=1), STILL holding queued 0x1001!
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x42, 0x20, 0x06, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00}));
  toCtrl.clear();
  assert(txIn.pos < txIn.bytes.size() && !shim.hasTxWork(true));

  // Feed 0x2042 Command Complete followed back-to-back by another ExtAdvReport
  const uint8_t cc2042AndAdv[] = {
      0x04, 0x0e, 0x04, 0x01, 0x42, 0x20, 0x00,
      0x04, 0x3e, 0x03, 0x0d, 0x01, 0x55,
  };
  rxOut.clear();
  const size_t c1 = shim.forwardRealRx(cc2042AndAdv, sizeof(cc2042AndAdv), [&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert(c1 == 7u);
  assert(rxOut.empty());
  assert(shim.leScanActive);
  assert(shim.rxAvailable() == 9u);
  shim.drainRx([&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x00, 0x04, 0x01}));
  assert(txIn.pos < txIn.bytes.size() && shim.hasTxWork(true));
  // Trailing ExtAdvReport passes cleanly afterward
  rxOut.clear();
  assert(shim.forwardRealRx(cc2042AndAdv + c1, sizeof(cc2042AndAdv) - c1, [&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  }) == 6u);
  assert(rxOut.size() == 6u && rxOut[3] == 0x0du);

  // Queued host 0x1001 now flows immediately!
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && (toCtrl[0] == std::vector<uint8_t>{0x01, 0x01, 0x10, 0x00}));
  toCtrl.clear();

  // 3. Dynamic reconfigure while leScanActive == true -> 3-step: 0x2042(0) -> 0x2041 -> 0x2042(1).
  txIn.push({0x01, 0x05, 0x20, 0x06, 0x11, 0x22, 0x33, 0x44, 0x55, 0xc6});  // set random addr
  drainAllTx(shim, txIn, toCtrl, toHost);
  const uint8_t cc2005Ok[] = {4, 0x0e, 4, 1, 5, 0x20, 0};
  assert(shim.forwardRealRx(cc2005Ok, sizeof(cc2005Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  txIn.push({0x01, 0xd0, 0xfd, 0x0b, 0x04, 0x01, 0x01, 0x00, 0x01, 0x01, 0x00, 0x60, 0x00, 0x30, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2u);
  assert((toCtrl[1] == std::vector<uint8_t>{0x01, 0x42, 0x20, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
  toCtrl.clear();

  const uint8_t cc2042Ok[7] = {0x04, 0x0e, 0x04, 0x01, 0x42, 0x20, 0x00};
  assert(shim.forwardRealRx(cc2042Ok, sizeof(cc2042Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x41, 0x20, 0x08, 0x01, 0x00, 0x01, 0x01, 0x60, 0x00, 0x30, 0x00}));
  toCtrl.clear();

  // Simulate 0x2041 error (0x12) -> immediately aborts and returns SRS reply with status 0x12.
  const uint8_t cc2041Err[7] = {0x04, 0x0e, 0x04, 0x01, 0x41, 0x20, 0x12};
  assert(shim.forwardRealRx(cc2041Err, sizeof(cc2041Err), [](const uint8_t *, size_t n) { return n; }) == 7u);
  rxOut.clear();
  shim.drainRx([&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x12, 0x04, 0x01}));
  assert(!shim.leScanActive && !shim.txPending());

  // 3b. Reconfigure while active when intermediate 0x2042(0) fails (0x0c) -> abort, keep leScanActive, do not stage 0x2041.
  txIn.push({0x01, 0xd0, 0xfd, 0x0b, 0x04, 0x01, 0x01, 0x00, 0x01, 0x01, 0x00, 0x60, 0x00, 0x30, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  toCtrl.clear();
  const uint8_t cc2041OkReconf[7] = {0x04, 0x0e, 0x04, 0x01, 0x41, 0x20, 0x00};
  assert(shim.forwardRealRx(cc2041OkReconf, sizeof(cc2041OkReconf), [](const uint8_t *, size_t n) { return n; }) == 7u);
  drainAllTx(shim, txIn, toCtrl, toHost);
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2042Ok, sizeof(cc2042Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert(shim.leScanActive);
  rxOut.clear();
  shim.drainRx([&](const uint8_t *p, size_t n) { rxOut.insert(rxOut.end(), p, p + n); return n; });
  txIn.push({0x01, 0xd0, 0xfd, 0x0b, 0x04, 0x01, 0x01, 0x00, 0x01, 0x01, 0x00, 0x60, 0x00, 0x30, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && toCtrl[0][1] == 0x42u);
  toCtrl.clear();
  const uint8_t cc2042Err[7] = {0x04, 0x0e, 0x04, 0x01, 0x42, 0x20, 0x0c};
  assert(shim.forwardRealRx(cc2042Err, sizeof(cc2042Err), [](const uint8_t *, size_t n) { return n; }) == 7u);
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.empty());
  rxOut.clear();
  shim.drainRx([&](const uint8_t *p, size_t n) { rxOut.insert(rxOut.end(), p, p + n); return n; });
  assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x0c, 0x04, 0x01}));
  assert(shim.leScanActive && !shim.txPending());

  // 3c. Rejected standalone disable (enable=0) keeps leScanActive true.
  txIn.push({0x01, 0xd0, 0xfd, 0x0b, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2042Err, sizeof(cc2042Err), [](const uint8_t *, size_t n) { return n; }) == 7u);
  rxOut.clear();
  shim.drainRx([&](const uint8_t *p, size_t n) { rxOut.insert(rxOut.end(), p, p + n); return n; });
  assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x0c, 0x04, 0x01}));
  assert(shim.leScanActive && !shim.txPending());

  // 4. Stop scan (enable=0) -> single 0x2042(0) -> SRS reply status 0x00.
  txIn.push({0x01, 0xd0, 0xfd, 0x0b, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x42, 0x20, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
  assert(shim.forwardRealRx(cc2042Ok, sizeof(cc2042Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  rxOut.clear();
  shim.drainRx([&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x00, 0x04, 0x01}));
  assert(!shim.leScanActive && !shim.txPending());

  // 5. SRS _SRS_LESetScanEnableWithParametersMultiCore (0xfdd0 sub 0x04 0x39, 38 B start + 32 B stop).
  toCtrl.clear();
  std::vector<uint8_t> mcStart(4 + 38, 0x00);
  mcStart[0] = 0x01u; mcStart[1] = 0xd0u; mcStart[2] = 0xfdu; mcStart[3] = 38u;
  mcStart[4 + 0] = 0x04u; mcStart[4 + 1] = 0x39u; mcStart[4 + 2] = 0x02u;
  mcStart[4 + 3] = 0x01u;   // filter_dup = 1
  mcStart[4 + 9] = 0x01u;   // core 0 enabled
  mcStart[4 + 13] = 0x02u;  // priority = 2
  mcStart[4 + 16] = 0x01u;  // own_addr_type = 1 (random addr set above)
  mcStart[4 + 17] = 0x00u;  // filter_policy = 0
  mcStart[4 + 18] = 0x01u;  // scanning_phys = 1M
  mcStart[4 + 20] = 0x01u;  // scan_type = active
  mcStart[4 + 21] = 0xe0u; mcStart[4 + 22] = 0x01u;  // interval = 0x01e0 (300ms)
  mcStart[4 + 23] = 0x30u; mcStart[4 + 24] = 0x00u;  // window = 0x0030 (30ms)
  txIn.push(mcStart.data(), mcStart.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x41, 0x20, 0x08, 0x01, 0x00, 0x01, 0x01, 0xe0, 0x01, 0x30, 0x00}));
  toCtrl.clear();

  const uint8_t cc2041Ok[7] = {0x04, 0x0e, 0x04, 0x01, 0x41, 0x20, 0x00};
  assert(shim.forwardRealRx(cc2041Ok, sizeof(cc2041Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x42, 0x20, 0x06, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00}));
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2042Ok, sizeof(cc2042Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  rxOut.clear();
  shim.drainRx([&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x00, 0x04, 0x39}));
  assert(shim.leScanActive && !shim.txPending());

  // MultiCore stop (32 B, core0_en=0) -> single 0x2042(0) -> reply echoing 04 39.
  std::vector<uint8_t> mcStop(4 + 32, 0x00);
  mcStop[0] = 0x01u; mcStop[1] = 0xd0u; mcStop[2] = 0xfdu; mcStop[3] = 32u;
  mcStop[4 + 0] = 0x04u; mcStop[4 + 1] = 0x39u; mcStop[4 + 2] = 0x02u;
  txIn.push(mcStop.data(), mcStop.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x42, 0x20, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
  assert(shim.forwardRealRx(cc2042Ok, sizeof(cc2042Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  rxOut.clear();
  shim.drainRx([&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x06, 0x01, 0xd0, 0xfd, 0x00, 0x04, 0x39}));
  assert(!shim.leScanActive && !shim.txPending());

  // 6. _BCM_OlympicLESetScanEnable (0xfe29) -> one 0x2042, which leaves the parameters as 0x2041 set them -> its own reply.
  for (const bool on : {true, false}) {
    toCtrl.clear();
    txIn.push({0x01, 0x29, 0xfe, 0x09, uint8_t(on ? 0x43 : 0x00), 0x02, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00});
    drainAllTx(shim, txIn, toCtrl, toHost);
    assert(toCtrl.size() == 1u);
    assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x42, 0x20, 0x06, on, on, 0x00, 0x00, 0x00, 0x00}));
    assert(shim.forwardRealRx(cc2042Ok, sizeof(cc2042Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
    rxOut.clear();
    shim.drainRx([&](const uint8_t *p, size_t n) {
      rxOut.insert(rxOut.end(), p, p + n);
      return n;
    });
    assert((rxOut == std::vector<uint8_t>{0x04, 0x0e, 0x04, 0x01, 0x29, 0xfe, 0x00}));
    assert(shim.leScanActive == on && !shim.txPending());
  }
}

static void testMissingScanReply()
{
  PianoBtHciShim shim;
  Fifo in;
  in.push({1, 0x29, 0xfe, 9, 0x43, 2, 1, 0, 1, 0, 0, 0, 0, 1, 3, 0x0c, 0});
  auto take = [&](uint8_t *p, uint32_t n) { return in.take(p, n); };
  assert(shim.pullFrame(take) == 1 && shim.txBuf[1] == 0x42);
  shim.consumeForwarded(700);
  const uint64_t end = 700 + shim.kReplyTimeoutUs;
  for (unsigned i = 0; i < 100001; ++i) {
    assert(!shim.expireReply(700 + i) && !shim.pullFrame(take));
    assert(in.pos == 13 && !shim.hasTxWork(true));
  }
  assert(shim.replyWaitUs(end - 1) == 1 && !shim.expireReply(end - 1));
  // A split unrelated event must survive both expiry and Reset under TTY backpressure.
  const uint8_t event[] = {4, 0x10, 1, 0};
  auto blocked = [](const uint8_t *, size_t) -> size_t { return 0; };
  assert(shim.forwardRealRx(event, 1, blocked) == 1);
  assert(shim.expireReply(end) && !shim.expireReply(end + 1));
  // The H4 indicator alone could still begin the stale CC. Do not emit it.
  assert(shim.drainHeldRx(blocked) && shim.rxFramer.pos == 0);
  assert(!shim.replyWaitUs(end) && shim.hasTxWork(true));
  assert(shim.pullFrame(take) == 1 && shim.txHave == 4 && in.pos == in.bytes.size());
  assert(!std::memcmp(shim.txBuf, in.bytes.data() + 13, 4));
  shim.consumeForwarded(end);
  assert(!shim.txPending());
  std::vector<uint8_t> rx;
  auto accept = [&](const uint8_t *p, size_t n) { rx.insert(rx.end(), p, p + n); return n; };
  shim.drainRx(accept);
  assert(shim.forwardRealRx(event + 1, 1, blocked) == 1);
  assert(!shim.drainHeldRx(blocked) && shim.drainHeldRx(accept));
  assert(shim.forwardRealRx(event + 2, 2, accept) == 2);
  assert((rx == std::vector<uint8_t>{4, 0x0e, 4, 1, 0x29, 0xfe, 3, 4, 0x10, 1, 0}));
}

// Use physical commands and actual H4 bytes for both translation paths. The
// controller has no transaction ID to distinguish a delayed reply from a new one.
struct TimeoutFixture {
  PianoBtHciShim shim;
  Fifo in;
  std::vector<uint8_t> out;
  static constexpr uint64_t end = 123 + PianoBtHciShim::kReplyTimeoutUs;
  int pull() { return shim.pullFrame([&](uint8_t *p, uint32_t n) { return in.take(p, n); }); }
  void send(uint8_t op)
  {
    assert(pull() == 1 && shim.txBuf[1] == op);
    shim.consumeForwarded(123);
  }
  void receive(const uint8_t *p, size_t len)
  {
    for (size_t i = 0; i < len; ++i) {
      assert(shim.forwardRealRx(p + i, 1, [&](const uint8_t *b, size_t n) {
        out.insert(out.end(), b, b + n);
        return n;
      }) == 1);
    }
  }
  void drain(size_t budget = 4096)
  {
    shim.drainRx([&](const uint8_t *p, size_t n) {
      if (n > budget) n = budget;
      out.insert(out.end(), p, p + n);
      budget -= n;
      return n;
    });
  }
  void scan() { in.push({1, 0x29, 0xfe, 9, 1, 2, 1, 0, 1, 0, 0, 0, 0}); }
  void direct(bool address)
  {
    if (address) {
      shim.advSetCreatedMask |= 4;
      in.push({1, 0x35, 0x20, 7, 2, 1, 2, 3, 4, 5, 6});
    } else {
      in.push({1, 0x42, 0x20, 6, 0, 0, 0, 0, 0, 0});
    }
  }
  void start(bool address)
  {
    if (!address) {
      scan();
      send(0x42);
      return;
    }
    in.push({1, 0x35, 0x20, 7, 2, 1, 2, 3, 4, 5, 6});
    assert(pull() == 2);
    drain();
    out.clear();
    uint8_t params[29] = {1, 0x36, 0x20, 25, 2};
    params[14] = 1;
    in.push(params, sizeof(params));
    send(0x36);
    const uint8_t ok[] = {4, 0x0e, 5, 1, 0x36, 0x20, 0, 4};
    receive(ok, sizeof(ok));
    send(0x35);
    assert(out.empty() && shim.advRandReplayed == 1);
  }
};

struct ParameterFixture : TimeoutFixture {
  uint8_t op;
  explicit ParameterFixture(uint8_t opcode) : op(opcode) {}

  void command(bool direct = false)
  {
    if (op == 0x41) {
      if (direct) in.push({1, 0x41, 0x20, 8, 0, 0, 1, 1, 16, 0, 16, 0});
      else in.push({1, 0xd0, 0xfd, 11, 4, 1, 1, 0, 0, 0, 0, 16, 0, 16, 0});
    } else {
      uint8_t params[31] = {1, op, 0x20, uint8_t(op == 0x36 ? 25 : 27), uint8_t(direct ? 16 : 2)};
      in.push(params, 4 + params[3]);
    }
  }

  std::vector<uint8_t> reply(bool cs, uint8_t status) const
  {
    if (cs) return {4, 15, 4, status, 1, op, 0x20};
    if (op == 0x41) return {4, 14, 4, 1, op, 0x20, status};
    return {4, 14, 5, 1, op, 0x20, status, 0xf9};
  }

  void finish(std::vector<uint8_t> expected, bool cs)
  {
    if (op == 0x41) {
      if (!cs) {
        send(0x42);
        assert(shim.replyWaitUs(123) == shim.kReplyTimeoutUs);
        const uint8_t enabled[] = {4, 14, 4, 1, 0x42, 0x20, 0};
        receive(enabled, sizeof enabled);
      }
      drain();
      expected.insert(expected.end(), {4, 14, 6, 1, 0xd0, 0xfd, uint8_t(cs ? 12 : 0), 4, 1});
    } else {
      const auto event = reply(cs, cs ? 12 : 0);
      expected.insert(expected.end(), event.begin(), event.end());
      assert(shim.advSetCreatedMask == (cs ? 0 : 4));
    }
    assert(out == expected && !shim.txPending() && !shim.fencedOpcode());
  }
};

static void testParameterBacklog()
{
  for (uint8_t op : {0x41, 0x36, 0x7f})
  for (bool cs : {false, true})
  for (bool late : {false, true})
  for (size_t used : {0, 1022, 1024}) {
    const auto event = ParameterFixture(op).reply(cs, cs ? 12 : 0);
    for (size_t bytes = 0; bytes <= event.size(); ++bytes) {
      ParameterFixture f(op);
      f.command();
      f.send(op);
      if (late) {
        assert(f.shim.expireReply(f.end));
        f.drain();
        f.out.clear();
        f.command();
        assert(!f.pull() && f.shim.heldLen);
      }
      std::vector<uint8_t> expected(used, 0x55);
      assert(f.shim.enqueueRx(expected.data(), used));
      std::vector<uint8_t> raw = {2, 1, 0, 7, 0, 4, 14, 4, 1, op, 0x20, 12};
      expected.insert(expected.end(), raw.begin(), raw.end());
      raw.insert(raw.end(), event.begin(), event.begin() + bytes);
      sm8750bt::H4Decoder decoder;
      decoder.feed(raw.data(), raw.size(), [&](uint8_t type, const uint8_t *p, size_t n) {
        if (type == sm8750bt::kH4Event) f.shim.observeControllerEvent(p, n);
      });
      auto blocked = [](const uint8_t *, size_t) -> size_t { return 0; };
      if (!f.shim.canDrainRx()) assert(!f.shim.forwardRealRx(raw.data(), raw.size(), blocked));
      const uint64_t deadline = late ? f.shim.kReplyTimeoutUs : f.end;
      assert(!f.shim.expireReply(deadline - 1));
      if (bytes < event.size()) {
        assert(f.shim.replyWaitUs(deadline - 1) == 1);
        assert(f.shim.expireReply(deadline) && f.shim.recoveryFailed() == late);
        if (!late) {
          f.drain();
          assert(f.out.size() == used + (op == 0x41 ? 9 : 7) && f.out[used + 6] == 3);
        }
        continue;
      }
      assert(!f.shim.replyWaitUs(deadline) && !f.shim.expireReply(deadline + 1));
      assert(!f.shim.recoveryFailed() && !f.shim.hasTxWork() && !f.shim.advSetCreatedMask);
      f.drain();
      f.receive(raw.data(), raw.size());
      if (late) {
        assert(f.out == expected && f.shim.hasTxWork() && !f.shim.advSetCreatedMask);
        f.send(op);
        const auto fresh = f.reply(false, 0);
        f.receive(fresh.data(), fresh.size());
      }
      f.finish(expected, cs && !late);
    }
  }
}

static void testDirectParameterHandoff()
{
  for (uint8_t op : {0x36, 0x7f}) {
    ParameterFixture f(op);
    f.command();
    f.send(op);
    // A status-only success lacks TX power. A short rejection is valid.
    uint8_t shortCC[] = {4, 14, 4, 1, op, 0x20, 0};
    f.shim.observeControllerEvent(shortCC + 1, sizeof shortCC - 1);
    assert(f.shim.replyWaitUs(f.end - 1) == 1);
    shortCC[6] = 12;
    f.shim.observeControllerEvent(shortCC + 1, sizeof shortCC - 1);
    assert(!f.shim.expireReply(f.end));
    f.receive(shortCC, sizeof shortCC);
    assert(!f.shim.txPending() && f.out == std::vector<uint8_t>(shortCC, shortCC + 7));
  }

  for (uint8_t op : {0x41, 0x36, 0x7f}) {
    ParameterFixture f(op);
    f.command(true);
    f.send(op);
    f.shim.resetSession();
    f.command();
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    assert(f.shim.resetPending() && f.shim.heldLen);
    const uint8_t reset[] = {4, 14, 4, 1, 3, 0x0c, 0};
    f.receive(reset, sizeof reset);
    assert(!f.shim.directPending() && f.shim.hasTxWork());
    f.send(op);
    f.out.clear();
    const auto fresh = f.reply(false, 0);
    f.receive(fresh.data(), fresh.size());
    f.finish({}, false);
  }

  for (uint8_t op : {0x41, 0x36, 0x7f})
  for (bool cs : {false, true}) {
    const auto old = ParameterFixture(op).reply(cs, 12);
    for (size_t split = 0; split < old.size(); ++split) {
      ParameterFixture f(op);
      f.command(true);
      f.send(op);
      f.receive(old.data(), split);
      f.shim.resetSession();
      f.command();
      assert(!f.pull() && f.shim.heldLen);
      f.shim.observeControllerEvent(old.data() + 1, old.size() - 1);
      assert(!f.shim.expireReply(f.end) && !f.shim.hasTxWork());
      f.receive(old.data() + split, old.size() - split);
      assert(f.out.empty() && f.shim.hasTxWork());
      f.send(op);
      const auto fresh = f.reply(false, 0);
      f.receive(fresh.data(), fresh.size());
      f.finish({}, false);
    }
  }
}

enum class BacklogCase { Active, LateTranslation, LateDirect };

static void checkReplyBehindAcl(BacklogCase mode, bool address, bool cs, size_t used, size_t bytes)
{
  TimeoutFixture f;
  const uint8_t op = address ? 0x35 : 0x42;
  const bool late = mode != BacklogCase::Active;
  if (mode == BacklogCase::LateDirect) {
    f.direct(address);
    f.send(op);
    f.shim.resetSession();
  } else {
    f.start(address);
    if (late) {
      assert(f.shim.expireReply(f.end));
      f.drain();
      f.out.clear();
    }
  }
  if (late) {
    if (address) f.in.push({1, 0x35, 0x20, 7, 2, 6, 5, 4, 3, 2, 1});
    else f.scan();
    assert(!f.shim.pullFrame([&](uint8_t *p, uint32_t n) { return f.in.take(p, n); }, f.end));
    assert(f.shim.heldLen);
  }

  std::vector<uint8_t> expected(used, 0x55);
  assert(f.shim.enqueueRx(expected.data(), used));
  // The ACL payload itself looks like a complete matching CC.
  std::vector<uint8_t> raw = {2, 1, 0, 7, 0, 4, 14, 4, 1, op, 0x20, 0};
  expected.insert(expected.end(), raw.begin(), raw.end());
  const uint8_t cc[] = {4, 14, 4, 1, op, 0x20, 0};
  const uint8_t status[] = {4, 15, 4, 12, 1, op, 0x20};
  const uint8_t *reply = cs ? status : cc;
  raw.insert(raw.end(), reply, reply + bytes);
  sm8750bt::H4Decoder decoder;
  for (uint8_t b : raw) {
    decoder.feed(&b, 1, [&](uint8_t type, const uint8_t *packet, size_t n) {
      if (type == sm8750bt::kH4Event) f.shim.observeControllerEvent(packet, n);
    });
  }
  f.drain(0);
  auto blocked = [](const uint8_t *, size_t) -> size_t { return 0; };
  if (!f.shim.canDrainRx()) assert(!f.shim.forwardRealRx(raw.data(), raw.size(), blocked));
  const uint64_t deadline = f.end + (late ? f.shim.kReplyTimeoutUs : 0);
  assert(!f.shim.expireReply(deadline - 1));
  if (bytes < sizeof cc) {
    assert(f.shim.replyWaitUs(deadline - 1) == 1);
    assert(f.shim.expireReply(deadline) && f.shim.recoveryFailed() == late);
    if (!late) {
      f.drain();
      expected.resize(used);
      expected.insert(expected.end(), {4, 14, 4, 1, uint8_t(address ? 0x36 : 0x29), uint8_t(address ? 0x20 : 0xfe), 3});
      assert(f.out == expected && f.shim.fencedOpcode() == (0x2000 | op));
    }
    return;
  }

  assert(!f.shim.replyWaitUs(deadline) && !f.shim.expireReply(deadline + 1));
  assert(!f.shim.recoveryFailed() && !f.shim.hasTxWork() && !f.shim.advSetRandAppliedMask);
  f.drain();
  f.receive(raw.data(), raw.size());
  f.drain();
  if (late) {
    assert(f.out == expected && f.shim.hasTxWork() && !f.shim.advSetRandAppliedMask);
    f.send(op);
    if (!address) assert(f.shim.replyWaitUs(123) == f.shim.kReplyTimeoutUs);
    f.receive(cc, sizeof cc);
    f.drain();
    expected.insert(expected.end(), {4, 14, 4, 1, uint8_t(address ? 0x35 : 0x29), uint8_t(address ? 0x20 : 0xfe), 0});
  } else if (address) {
    expected.insert(expected.end(), {4, 14, 5, 1, 0x36, 0x20, uint8_t(cs ? 12 : 0), 4});
  } else {
    expected.insert(expected.end(), {4, 14, 4, 1, 0x29, 0xfe, uint8_t(cs ? 12 : 0)});
  }
  assert(f.out == expected && !f.shim.txPending());
  assert(f.shim.advSetRandAppliedMask == (address && (late || !cs) ? 4 : 0));
}

static void testHeldScan()
{
  for (bool queued : {false, true}) {
    TimeoutFixture f;
    f.shim.leScanActive = true;
    f.direct(false);
    f.send(0x42);
    f.scan();
    if (queued) f.in.push({1, 3, 0x0c, 0});
    assert(!f.pull() && f.shim.txPending() && !f.shim.hasTxWork(queued));
    assert(f.shim.replyWaitUs(0) == PianoBtHciShim::kReplyTimeoutUs);
    const uint8_t refused[] = {4, 14, 4, 1, 0x42, 0x20, 0x0c};
    sm8750bt::PianoBtWakeGate gate;
    const auto noop = [] {};
    const auto yes = [] { return true; };
    const auto no = [] { return false; };
    assert(gate.waitIfIdle(!f.shim.hasTxWork(queued), gate.load(), false, yes, no, yes, noop,
                           [&] { gate.kick(noop); }, noop, noop, noop));
    assert(gate.load() == 1);
    f.receive(refused, 6);
    assert(!f.shim.hasTxWork(queued));
    f.receive(refused + 6, 1);
    assert(f.shim.leScanActive && f.shim.hasTxWork(queued));
    f.send(0x42);
  }
  TimeoutFixture timeout;
  timeout.direct(false);
  timeout.send(0x42);
  timeout.scan();
  assert(!timeout.pull() && timeout.shim.expireReply(PianoBtHciShim::kReplyTimeoutUs));
  assert(timeout.shim.recoveryFailed());

  for (uint8_t op : {0x0b, 0x0c, 0x41, 0x42, 0x35}) {
    unsigned logged = 0;
    auto log = [&](uint16_t opcode, uint8_t status) {
      assert(opcode == (0x2000u | op) && status == 0x0c);
      ++logged;
    };
    uint8_t cc[] = {14, 4, 1, op, 0x20, 0x0c};
    const uint8_t cs[] = {15, 4, 0x0c, 1, op, 0x20};
    PianoBtHciShim::logScanRefusal(cc, sizeof cc, log);
    PianoBtHciShim::logScanRefusal(cs, sizeof cs, log);
    PianoBtHciShim::logScanRefusal(cc, sizeof cc - 1, log);
    cc[5] = 0;
    PianoBtHciShim::logScanRefusal(cc, sizeof cc, log);
    assert(logged == (op == 0x35 ? 0u : 2u));
  }
}

static void testRepliesBehindAcl()
{
  for (auto mode : {BacklogCase::Active, BacklogCase::LateTranslation, BacklogCase::LateDirect})
    for (bool address : {false, true})
      for (bool cs : {false, true})
        for (size_t used : {0, 1022, 1024})
          for (size_t bytes = 0; bytes <= 7; ++bytes)
            checkReplyBehindAcl(mode, address, cs, used, bytes);

  // A direct send owns the first CC even if a translation shares its opcode.
  TimeoutFixture f;
  f.direct(false);
  f.send(0x42);
  // Inject the overlapping wire state directly. Normal pulls now serialize these two commands.
  const uint8_t params[] = {1, 2, 1, 0, 1, 0, 0, 0, 0};
  f.shim.startBcmScanTranslation(params);
  f.send(0x42);
  const uint8_t cc[] = {14, 4, 1, 0x42, 0x20, 0};
  f.shim.observeControllerEvent(cc, sizeof cc);
  assert(f.shim.replyWaitUs(f.end - 1) == 1);
  f.shim.observeControllerEvent(cc, sizeof cc);
  f.shim.resetSession();
  f.scan();
  assert(!f.pull() && f.shim.heldLen && !f.shim.expireReply(f.end + 1));
  const uint8_t replies[] = {4, 14, 4, 1, 0x42, 0x20, 0, 4, 14, 4, 1, 0x42, 0x20, 0};
  f.receive(replies, 7);
  assert(!f.shim.hasTxWork() && !f.shim.expireReply(f.end + 1));
  f.receive(replies + 7, 7);
  assert(f.out.empty() && f.shim.hasTxWork());
}

static void testLateTranslatedReplies()
{
  for (bool address : {false, true}) for (bool cs : {false, true}) for (size_t split = 0; split < 7; ++split) {
    TimeoutFixture f;
    f.start(address);
    const uint8_t op = address ? 0x35 : 0x42;
    const uint8_t cc[] = {4, 0x0e, 4, 1, op, 0x20, 0};
    const uint8_t status[] = {4, 0x0f, 4, 0x0c, 1, op, 0x20};
    const uint8_t *late = cs ? status : cc;
    f.receive(late, split);
    f.in.push({1, 3, 0x0c, 0});
    if (address) {
      // Re-create the advertising set so the next address is a real FIFO entry.
      const uint8_t params[29] = {1, 0x36, 0x20, 25, 2};
      f.in.push(params, sizeof(params));
      f.in.push({1, 0x35, 0x20, 7, 2, 6, 5, 4, 3, 2, 1});
    } else {
      f.scan();
    }
    assert(f.shim.expireReply(f.end));
    f.drain();
    assert((f.out == std::vector<uint8_t>{4, 0x0e, 4, 1, uint8_t(address ? 0x36 : 0x29),
                                          uint8_t(address ? 0x20 : 0xfe), 3}));
    f.out.clear();
    f.send(3);
    const size_t queued = f.in.pos;
    assert(!f.pull() && !f.shim.hasTxWork(true) && f.in.pos == queued);
    f.receive(late + split, 7 - split);
    f.drain();
    assert(f.out.empty() && !f.shim.pendingSetRandCount && !f.shim.leScanActive);
    assert(!f.pull() && !f.shim.hasTxWork(true) && f.in.pos == queued);
    const uint8_t reset[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
    f.receive(reset, 6);
    assert(!f.pull());
    f.receive(reset + 6, 1);
    assert(f.out == std::vector<uint8_t>(reset, reset + 7));
    f.out.clear();
    assert(f.shim.hasTxWork(true));
    if (address) {
      assert(!f.shim.advSetCreatedMask && !f.shim.advSetRandAppliedMask);
      f.send(0x36);
      const uint8_t created[] = {4, 0x0e, 5, 1, 0x36, 0x20, 0, 4};
      f.receive(created, sizeof(created));
      assert(f.out == std::vector<uint8_t>(created, created + 8));
      f.out.clear();
    }
    f.send(op);
    assert(f.shim.pendingSetRandCount == unsigned(address));
    f.receive(cc, 7);
    f.drain();
    assert(!f.shim.pendingSetRandCount && !f.shim.txPending());
    assert((f.out == std::vector<uint8_t>{4, 0x0e, 4, 1, uint8_t(address ? 0x35 : 0x29),
                                          uint8_t(address ? 0x20 : 0xfe), 0}));
    assert(f.shim.leScanActive == !address && !f.pull());
    if (address) {
      const uint8_t fresh[] = {6, 5, 4, 3, 2, 1};
      assert(f.shim.advSetRandAppliedMask == (1u << 2));
      assert(!std::memcmp(f.shim.advSetRandAddr[2], fresh, sizeof(fresh)));
    }
  }
}

static void testRecoveryBoundaries()
{
  const uint8_t late[] = {4, 0x0e, 4, 1, 0x42, 0x20, 0};
  const uint8_t reset[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
  const uint8_t failed[] = {4, 0x0e, 4, 1, 3, 0x0c, 3};
  for (bool early : {false, true}) {
    TimeoutFixture f;
    f.start(false);
    assert(f.shim.expireReply(f.end));
    f.drain();
    f.out.clear();
    if (early) f.receive(late, sizeof(late));
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    if (!early) {
      f.in.push({1, 3, 0x0c, 0});
      assert(!f.pull());
      f.receive(failed, sizeof(failed));
      assert(f.out == std::vector<uint8_t>(failed, failed + 7));
      f.out.clear();
      f.send(3);
    }
    f.scan();
    assert(!f.pull() && !f.shim.hasTxWork(true));
    f.receive(reset, sizeof(reset));
    assert(f.out == std::vector<uint8_t>(reset, reset + 7));
    f.send(0x42);
  }
  // If the host did not request Reset, a single late reply drains the old
  // command. Its successor must survive intact even with an empty host FIFO.
  TimeoutFixture f;
  f.start(false);
  assert(f.shim.expireReply(f.end));
  f.drain();
  f.out.clear();
  f.scan();
  assert(!f.pull() && f.shim.txPending() && !f.shim.hasTxWork());
  assert(f.shim.hasTxWork(true));  // more host bytes may contain Reset
  f.receive(late, sizeof(late));
  assert(f.out.empty() && f.shim.hasTxWork());
  f.send(0x42);
  assert(f.shim.expireReply(f.end));
  f.drain();
  f.out.clear();
  f.in.push({1, 3, 0x0c, 0});
  f.send(3);
  f.receive(late, 5);
  f.shim.resetSession();
  f.scan();
  f.receive(late + 5, 2);
  assert(f.out.empty() && !f.pull());
  f.receive(reset, sizeof(reset));
  f.send(0x42);
}

static void testCloseWhileOnWire()
{
  for (bool direct : {false, true}) for (uint8_t error : {0, 0x0c})
  for (bool address : {false, true}) for (bool cs : {false, true}) for (size_t split = 0; split < 7; ++split) {
    TimeoutFixture f;
    const uint8_t op = address ? 0x35 : 0x42;
    if (direct) {
      f.direct(address);
      f.send(op);
    } else {
      f.start(address);
    }
    const uint8_t cc[] = {4, 0x0e, 4, 1, op, 0x20, error};
    const uint8_t status[] = {4, 0x0f, 4, error, 1, op, 0x20};
    const uint8_t *late = cs ? status : cc;
    f.receive(late, split);
    assert(f.out.empty());
    f.shim.resetSession();  // BlueTool closes before expiry. The radio stays up.
    assert(!f.shim.txPending() && !f.shim.replyWaitUs(124));
    if (address) f.in.push({1, 0x35, 0x20, 7, 2, 6, 5, 4, 3, 2, 1});
    else f.scan();
    assert(!f.pull() && !f.shim.pendingSetRandCount);
    f.receive(late + split, 7 - split);
    f.drain();
    assert(f.out.empty() && !f.shim.advSetRandAppliedMask && !f.shim.leScanActive);
    assert(f.shim.hasTxWork());
    f.send(op);
    assert(f.shim.pendingSetRandCount == unsigned(address));
    const uint8_t failed[] = {4, 0x0e, 4, 1, op, 0x20, 0x0c};
    f.receive(failed, 7);
    f.drain();
    assert((f.out == std::vector<uint8_t>{4, 0x0e, 4, 1, uint8_t(address ? 0x35 : 0x29),
                                          uint8_t(address ? 0x20 : 0xfe), 0x0c}));
    assert(!f.shim.advSetRandAppliedMask && !f.shim.pendingSetRandCount && !f.shim.leScanActive);
    assert(!f.shim.txPending());
  }
  // A close between preparation and UART submission has no wire reply to drain.
  TimeoutFixture f;
  f.scan();
  assert(f.pull() == 1);
  f.shim.resetSession();
  f.scan();
  f.send(0x42);
}

static void testDirectReplyOwnership()
{
  const uint8_t addr[] = {4, 0x0e, 4, 1, 0x35, 0x20, 0};
  const uint8_t scan[] = {4, 0x0f, 4, 0x0c, 1, 0x42, 0x20};
  const uint8_t reset[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
  for (bool address : {false, true}) {
    TimeoutFixture f;
    f.direct(address);
    assert(f.pull() == 1);  // prepared but never submitted
    f.shim.resetSession();
    f.direct(address);
    f.send(address ? 0x35 : 0x42);
    const uint8_t *event = address ? addr : scan;
    f.receive(event, 7);
    assert(f.out == std::vector<uint8_t>(event, event + 7));
    f.shim.resetSession();  // already answered, no fence
    f.scan();
    f.send(0x42);
  }
  for (bool recover : {false, true}) {
    TimeoutFixture f;
    for (bool address : {true, false, true}) {
      f.direct(address);
      f.send(address ? 0x35 : 0x42);
    }
    assert(f.shim.pendingSetRandCount == 2);
    f.shim.resetSession();
    f.receive(addr, sizeof addr);
    f.receive(scan, 6);
    f.shim.resetSession();
    f.receive(scan + 6, 1);
    f.direct(true);
    assert(!f.pull() && !f.shim.pendingSetRandCount && f.out.empty());
    if (recover) {
      f.in.push({1, 3, 0x0c, 0});
      f.send(3);
      assert(!f.pull());
      f.receive(reset, sizeof reset);
      assert(f.out == std::vector<uint8_t>(reset, reset + 7));
      assert(f.pull() == 2 && !f.shim.pendingSetRandCount);  // set removed, cache locally
    } else {
      f.receive(addr, sizeof addr);
      assert(f.out.empty() && !f.shim.advSetRandAppliedMask);
      f.send(0x35);
      assert(f.shim.pendingSetRandCount == 1);
    }
  }
}

static void testOrdinaryResetHandoff()
{
  const uint8_t cc[] = {4, 14, 4, 1, 3, 0x0c, 0};
  const uint8_t cs[] = {4, 15, 4, 12, 1, 3, 0x0c};
  const uint8_t pending[] = {4, 15, 4, 0, 1, 3, 0x0c};
  for (const uint8_t *event : {cc, cs, pending}) for (size_t split = 0; split < 7; ++split) {
    TimeoutFixture f;
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    f.receive(event, split);
    f.shim.resetSession();
    f.receive(event + split, 7 - split);
    if (event == pending) f.receive(cc, sizeof cc);
    f.drain();
    assert(f.out.empty() && !f.shim.rxFramer.pos);
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    f.receive(cc, sizeof cc);
    assert(f.out == std::vector<uint8_t>(cc, cc + 7));
  }

  const struct { int count; bool withStatus; } cases[] = {{1, false}, {2, false}, {1, true}};
  for (uint8_t op : {0x41, 0x42, 0x35, 0x36, 0x7f})
  for (bool blocked : {false, true}) for (const auto [count, withStatus] : cases) {
    ParameterFixture f(op);
    for (int i = 0; i < count; ++i) {
      f.in.push({1, 3, 0x0c, 0});
      f.send(3);
    }
    f.shim.resetSession();
    if (op == 0x42 || op == 0x35) f.direct(op == 0x35);
    else f.command(true);
    f.send(op);
    f.shim.resetSession();
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    const uint8_t error[] = {4, 14, 4, 1, op, 0x20, 12};
    std::vector<uint8_t> raw, expected;
    if (blocked) {
      raw = expected = {2, 1, 0, 1, 0, 7};
      assert(!f.shim.forwardRealRx(raw.data(), raw.size(), [](const uint8_t *, size_t) { return 0; }));
    }
    auto event = [&](const uint8_t *p) {
      f.shim.observeControllerEvent(p + 1, 6);
      if (blocked) raw.insert(raw.end(), p, p + 7);
      else f.receive(p, 7);
    };
    for (int i = 0; i < count; ++i) {
      if (withStatus) event(pending);
      event(cc);
      assert(f.shim.replyWaitUs(123) == f.shim.kReplyTimeoutUs);
      assert(f.shim.fencedOpcode() == (0x2000 | op) && f.shim.resetPending() && f.out.empty());
    }
    event(error);
    assert(f.shim.replyWaitUs(123) && f.out.empty());
    event(cc);
    assert(!f.shim.replyWaitUs(123) && !f.shim.expireReply(f.end));
    if (blocked) {
      assert(f.shim.resetPending() && f.shim.fencedOpcode());
      f.receive(raw.data(), raw.size());
    }
    f.drain();
    expected.insert(expected.end(), cc, cc + 7);
    assert(f.out == expected && !f.shim.resetPending() && !f.shim.fencedOpcode());
  }
}

static void testOrphanReset()
{
  const uint8_t late[] = {4, 0x0e, 4, 1, 0x42, 0x20, 0};
  const uint8_t success[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
  const uint8_t own[] = {4, 0x0e, 4, 1, 3, 0x0c, 3};
  for (bool drained : {false, true}) for (bool cs : {false, true})
  for (uint8_t error : {0, 0x0c}) for (size_t split = 0; split < 7; ++split) {
    TimeoutFixture f;
    f.start(false);
    assert(f.shim.expireReply(f.end));
    f.drain();
    f.out.clear();
    if (drained) f.receive(late, sizeof late);
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    const uint8_t cc[] = {4, 0x0e, 4, 1, 3, 0x0c, error};
    const uint8_t status[] = {4, 0x0f, 4, error, 1, 3, 0x0c};
    const uint8_t *event = cs ? status : cc;
    f.receive(event, split);
    assert(f.out.empty());
    f.shim.resetSession();
    f.in.push({1, 3, 0x0c, 0});
    assert(!f.pull());
    f.receive(event + split, 7 - split);
    f.drain();
    assert(f.out.empty() && !f.shim.hasDrainableRx() && !f.shim.rxFramer.pos);
    if (cs && error) {
      assert(f.shim.recoveryFailed() && !f.pull());
      continue;
    }
    if (cs) {
      assert(!f.pull() && f.shim.replyWaitUs(124));
      f.receive(success, sizeof success);
      assert(f.out.empty());
    }
    f.send(3);
    f.receive(own, sizeof own);
    assert(f.out == std::vector<uint8_t>(own, own + sizeof own));
  }
  // UART has already buffered the entire event. The old TTY can also
  // close during a short write, leaving an undelivered suffix in replyFlush.
  for (size_t accepted = 0; accepted < sizeof success; ++accepted) {
    TimeoutFixture f;
    f.start(false);
    f.shim.resetSession();
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    f.shim.observeControllerEvent(success + 1, sizeof success - 1);
    assert(!f.shim.expireReply(f.end + 1) && !f.shim.replyWaitUs(124));
    assert(f.shim.forwardRealRx(success, sizeof success, [&](const uint8_t *, size_t n) {
      assert(n == sizeof success);
      return accepted;
    }) == sizeof success);
    assert(!f.shim.hasTxWork(true));
    f.shim.resetSession();
    f.in.push({1, 3, 0x0c, 0});
    f.send(3);
    f.receive(own, sizeof own);
    assert(f.out == std::vector<uint8_t>(own, own + sizeof own));
  }
}

static void testResetBehindFrames()
{
  const uint8_t acl[] = {2, 1, 0, 4, 0, 1, 3, 0x0c, 0};  // Reset bytes inside a payload
  const uint8_t version[] = {1, 1, 0x10, 0};
  const uint8_t reset[] = {1, 3, 0x0c, 0};
  const uint8_t cc[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
  for (bool address : {false, true}) for (unsigned mask = 1; mask < 8; ++mask) for (uint32_t cap : {1, 2, 64}) {
    TimeoutFixture f;
    f.start(address);
    assert(f.shim.expireReply(f.end));
    f.drain();
    f.out.clear();
    if (mask & 1) {
      if (address) f.in.push({1, 0x35, 0x20, 7, 2, 6, 5, 4, 3, 2, 1});
      else f.scan();
    }
    if (mask & 2) f.in.push(acl, sizeof acl);
    if (mask & 4) f.in.push(version, sizeof version);
    f.in.push(reset, sizeof reset);
    const size_t afterReset = f.in.bytes.size();
    f.in.push(version, sizeof version);
    unsigned seen = 0;
    for (unsigned i = 0; i < 32 && !(seen & 8); ++i) {
      const int action = f.shim.pullFrame([&](uint8_t *p, uint32_t n) {
        return f.in.take(p, n < cap ? n : cap);
      }, f.end + i);
      if (!action) {
        assert(f.shim.hasTxWork(f.in.pos < f.in.bytes.size()));
        continue;
      }
      assert(action == 1 && !f.shim.pendingSetRandCount);
      auto matches = [&](const uint8_t *p, size_t n) {
        return f.shim.txHave == n && !std::memcmp(f.shim.txBuf, p, n);
      };
      if (matches(acl, sizeof acl)) seen |= 2;
      else if (matches(version, sizeof version)) seen |= 4;
      else {
        assert(matches(reset, sizeof reset));
        seen |= 8;
      }
      f.shim.consumeForwarded(f.end + i);
    }
    assert(seen == ((mask & 6) | 8) && f.in.pos == afterReset);
    assert(!f.pull() && f.in.pos == afterReset && !f.shim.hasTxWork(true));
    f.receive(cc, sizeof cc);
    assert(f.out == std::vector<uint8_t>(cc, cc + sizeof cc));
    f.out.clear();
    if (mask & 1) {
      if (address) {
        // Reset removed the set, so this must take the ordinary cache path.
        assert(f.pull() == 2 && !f.shim.pendingSetRandCount);
        f.drain();
        assert(f.shim.advSetRandCachedMask == 4 && f.shim.advSetRandAddr[2][0] == 6);
      } else {
        f.send(0x42);
        const uint8_t reply[] = {4, 0x0e, 4, 1, 0x42, 0x20, 0};
        f.receive(reply, sizeof reply);
        f.drain();
        assert((f.out == std::vector<uint8_t>{4, 0x0e, 4, 1, 0x29, 0xfe, 0}));
      }
    }
    f.send(1);
    assert(!f.pull() && !f.shim.txPending());
  }
}

static void testRecoveryBackpressure()
{
  TimeoutFixture f;
  f.start(false);
  assert(f.shim.expireReply(f.end));
  f.drain();
  f.out.clear();
  // A second retry beyond the single returned credit cannot block Reset
  // or overwrite an undelivered completion. Exercise the longest H4 command.
  uint8_t srs[259] = {1, 0xd0, 0xfd, 255, 4, 0x39};
  f.in.push(srs, sizeof srs);
  assert(!f.pull());
  std::vector<uint8_t> full(f.shim.kRxBufBytes, 0x5a);
  assert(f.shim.enqueueRx(full.data(), full.size()));
  f.scan();
  f.in.push({1, 3, 0x0c, 0});
  assert(f.pull() == 2 && !f.pull());
  f.drain();
  full.insert(full.end(), {4, 0x0e, 6, 1, 0xd0, 0xfd, 3, 4, 0x39});
  assert(f.out == full);
  f.send(3);
  const uint8_t reset[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
  f.receive(reset, sizeof reset);
  f.send(0x42);

  // Cold recovery drops undecided wire bytes. A partial CC from the
  // powered-off controller must not prefix the next controller's reply.
  const uint8_t late[] = {4, 0x0e, 4, 1, 0x42, 0x20, 0};
  f.receive(late, 6);
  f.shim.resetController();
  f.out.clear();
  f.scan();
  f.send(0x42);
  f.receive(late, sizeof late);
  f.drain();
  assert((f.out == std::vector<uint8_t>{4, 0x0e, 4, 1, 0x29, 0xfe, 0}));
}

static void testRecoveryDeadline()
{
  for (bool close : {false, true}) for (int status : {-1, 0, 12}) {
    TimeoutFixture f;
    f.start(false);
    assert(f.shim.expireReply(f.end));
    f.drain();
    f.out.clear();
    f.in.push({1, 3, 0x0c, 0});
    assert(f.pull() == 1);
    f.shim.consumeForwarded(f.end);
    const uint64_t deadline = f.end + f.shim.kReplyTimeoutUs;
    assert(f.shim.replyWaitUs(f.end) == f.shim.kReplyTimeoutUs);
    if (close) f.shim.resetSession();
    f.scan();
    if (status >= 0) {
      const uint8_t cs[] = {4, 0x0f, 4, uint8_t(status), 1, 3, 0x0c};
      f.receive(cs, sizeof cs);
    }
    if (status <= 0) {
      // Neither an absent event nor a successful CS satisfies Reset's CC.
      assert(!f.shim.expireReply(deadline - 1) && f.shim.replyWaitUs(deadline - 1) == 1);
      assert(!f.pull() && f.shim.expireReply(deadline));
    }
    assert(f.shim.recoveryFailed() && !f.shim.replyWaitUs(deadline) && !f.pull());
    f.shim.resetController();
    assert(!f.shim.recoveryFailed() && !f.shim.staleOpcode);
    f.in = Fifo{};  // qbt_transport_power_result(false, ...) clears the TTY FIFO
    f.scan();
    f.send(0x42);
  }
  // A retry without either a late reply or a host Reset cannot wait forever.
  TimeoutFixture f;
  f.start(false);
  f.shim.resetSession();
  f.scan();
  assert(!f.pull() && !f.shim.hasTxWork());
  assert(f.shim.expireReply(f.shim.kReplyTimeoutUs) && f.shim.recoveryFailed());
}

static void testTimeoutWithFullRx()
{
  for (uint16_t hostOp : {0xfe29u, 0x2036u, 0xfdd0u}) for (size_t used : {1022u, 1024u}) {
    TimeoutFixture f;
    const bool srs = hostOp == 0xfdd0u;
    if (srs) {
      f.in.push({1, 0xd0, 0xfd, 11, 4, 1, 1, 0, 0, 0, 0, 16, 0, 16, 0});
      f.send(0x41);
    } else {
      f.start(hostOp == 0x2036u);
    }
    // Wrap the RX ring with a reader taking one byte at a time.
    std::vector<uint8_t> expected;
    for (size_t i = 0; i < used / 7; ++i)
      expected.insert(expected.end(), {4, 0x0e, 4, 1, uint8_t(i), 0xfc, 0});
    if (used == 1024) {
      expected[expected.size() - 5] = 6;
      expected.insert(expected.end(), {4, 1});
    }
    assert(expected.size() == used && f.shim.enqueueRx(expected.data(), used));
    assert(f.shim.expireReply(f.end) && !f.shim.expireReply(f.end + 1));
    f.drain(0);
    assert(f.out.empty() && !f.shim.hasTxWork(true));
    expected.insert(expected.end(), {4, 0x0e, uint8_t(srs ? 6 : 4), 1, uint8_t(hostOp), uint8_t(hostOp >> 8), 3});
    if (srs) expected.insert(expected.end(), {4, 1});
    for (size_t i = 0; i < expected.size(); ++i) f.drain(1);
    assert(f.out == expected && !f.shim.rxAvailable());
    f.drain();
    assert(f.out == expected && !f.shim.expireReply(f.end + 2));
  }
}

static void testExtAdvSetRandDeferredReplay()
{
  PianoBtHciShim shim;
  shim.resetController();

  // Exact Apple bluetoothd boot sequence: pre-program random addresses for handles 0, 7, 2, 5
  // via 0x2035 BEFORE any 0x207f (v2) creates the advertising sets, then create handle 2 with
  // 0x207f (27 B, own_addr_type=0x01), followed by queued 0x2037 and 0x2039.
  Fifo txIn;
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x00, 0xc2, 0x11, 0x22, 0x33, 0x44, 0x01});
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x02, 0xc2, 0x11, 0x22, 0x33, 0x44, 0x02});
  std::vector<uint8_t> v2Set2 = {0x01, 0x7f, 0x20, 0x1b};
  v2Set2.resize(4 + 27, 0x00);
  v2Set2[4 + 0] = 0x02;   // handle 2
  v2Set2[4 + 10] = 0x01;  // own_addr_type = random
  txIn.push(v2Set2.data(), v2Set2.size());
  txIn.push({0x01, 0x39, 0x20, 0x06, 0x01, 0x01, 0x02, 0x00, 0x00, 0x00});  // queued 0x2039 must wait!

  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  // Both 0x2035 pre-sets answered locally; only 0x207f forwarded; 0x2039 held while advRandTrans != Idle.
  assert(toHost.size() == 14u);
  assert(toCtrl.size() == 1u && toCtrl[0] == v2Set2);
  assert(shim.txPending());
  toHost.clear();
  toCtrl.clear();
  assert(txIn.pos < txIn.bytes.size() && !shim.hasTxWork(true));

  // Interleaved ExtAdvReport + 0x207f Command Complete (Selected_Tx_Power=0x04), 1 byte at a time
  // with 1-byte backpressure.
  const std::vector<uint8_t> rx1 = {
      0x04, 0x3e, 0x04, 0x0d, 0x01, 0x13, 0x00,        // interleaved ExtAdvReport
      0x04, 0x0e, 0x05, 0x01, 0x7f, 0x20, 0x00, 0x04,  // 0x207f CC (held!)
  };
  for (size_t pos = 0; pos < rx1.size();) {
    const size_t took = shim.forwardRealRx(rx1.data() + pos, 1, [&](const uint8_t *p, size_t n) -> size_t {
      if (!n) return 0;
      toHost.push_back(p[0]);
      return 1;
    });
    pos += took;
    if (!took) {
      (void)shim.forwardRealRx(rx1.data() + pos, rx1.size() - pos, [&](const uint8_t *p, size_t n) -> size_t {
        if (!n) return 0;
        toHost.push_back(p[0]);
        return 1;
      });
    }
  }
  assert(toHost.size() == 7u && toHost[1] == 0x3eu);
  assert(shim.hasReadyWork());  // synthetic 0x2035 is staged and MUST keep BT worker awake!
  assert(shim.advRandReplayed == 1u);
  toHost.clear();

  // Next TX drain emits replayed 0x2035 for handle 2 (still holding queued 0x2039!).
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x35, 0x20, 0x07, 0x02, 0xc2, 0x11, 0x22, 0x33, 0x44, 0x02}));
  toCtrl.clear();
  assert(txIn.pos < txIn.bytes.size() && !shim.hasTxWork(true));

  // Controller completes 0x2035 (ncmd=3) -> shim releases original 0x207f reply with ncmd=3 and tx_power=0x04.
  const uint8_t cc2035[7] = {0x04, 0x0e, 0x04, 0x03, 0x35, 0x20, 0x00};
  assert(shim.forwardRealRx(cc2035, sizeof(cc2035), [&](const uint8_t *p, size_t n) -> size_t {
    if (!n) return 0;
    toHost.push_back(p[0]);
    return 1;  // backpressure drainHeldRx
  }) == 7u);
  assert(shim.hasReadyWork());
  while (shim.hasReadyWork()) {
    (void)shim.drainHeldRx([&](const uint8_t *p, size_t n) -> size_t {
      if (!n) return 0;
      toHost.push_back(p[0]);
      return 1;
    });
  }
  assert((toHost == std::vector<uint8_t>{0x04, 0x0e, 0x05, 0x03, 0x7f, 0x20, 0x00, 0x04}));
  toHost.clear();
  assert(txIn.pos < txIn.bytes.size() && shim.hasTxWork(true));

  // Queued 0x2039 now flows cleanly, and subsequent 0x2035 rotation on created handle 2 forwards directly!
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x5f});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toHost.empty());
  assert(toCtrl.size() == 2u);
  assert(toCtrl[0][1] == 0x39u && toCtrl[0][2] == 0x20u);
  assert((toCtrl[1] == std::vector<uint8_t>{0x01, 0x35, 0x20, 0x07, 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x5f}));
  toCtrl.clear();

  // Error path 1: 8-byte 0x207f error CC (status 0x12) -> no replay, error flushed directly to host.
  std::vector<uint8_t> v2Set0 = v2Set2;
  v2Set0[4 + 0] = 0x00;
  txIn.push(v2Set0.data(), v2Set0.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  toCtrl.clear();
  const uint8_t cc207fErr[8] = {0x04, 0x0e, 0x05, 0x01, 0x7f, 0x20, 0x12, 0x00};
  assert(shim.forwardRealRx(cc207fErr, sizeof(cc207fErr), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == 8u);
  assert((toHost == std::vector<uint8_t>(cc207fErr, cc207fErr + 8)));
  assert(shim.advRandReplayed == 1u);
  assert(!shim.txPending());
  toHost.clear();

  // Error path 2: 7-byte Unknown HCI Command CC (plen=4, status=0x01) for 0x207f must not deadlock TX.
  txIn.push(v2Set0.data(), v2Set0.size());
  txIn.push({0x01, 0x03, 0x0c, 0x00});  // queued HCI_Reset must unblock after 7-byte error CC
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && toCtrl[0] == v2Set0);
  toCtrl.clear();
  const uint8_t cc207fShortErr[7] = {0x04, 0x0e, 0x04, 0x01, 0x7f, 0x20, 0x01};
  assert(shim.forwardRealRx(cc207fShortErr, sizeof(cc207fShortErr), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == 7u);
  assert((toHost == std::vector<uint8_t>(cc207fShortErr, cc207fShortErr + 7)));
  assert(!shim.txPending());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && (toCtrl[0] == std::vector<uint8_t>{0x01, 0x03, 0x0c, 0x00}));
  // The direct rotation of set 2 never replied. Only the Reset CC clears it.
  const uint8_t reset[] = {4, 0x0e, 4, 1, 3, 0x0c, 0};
  assert(shim.pendingSetRandCount == 1 && shim.replyWaitUs(0));
  assert(shim.forwardRealRx(reset, sizeof reset, [](const uint8_t *, size_t n) { return n; }) == sizeof reset);
  assert(!shim.pendingSetRandCount && !shim.replyWaitUs(0));
  toCtrl.clear();
  toHost.clear();

  // Error path 3: failed replayed 0x2035 CC must propagate error status in 0x2036 CC and not set applied mask.
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x03, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66});
  std::vector<uint8_t> v1Set3(4 + 25, 0x00);
  v1Set3[0] = 0x01; v1Set3[1] = 0x36; v1Set3[2] = 0x20; v1Set3[3] = 25;
  v1Set3[4 + 0] = 0x03; v1Set3[4 + 10] = 0x01;
  txIn.push(v1Set3.data(), v1Set3.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && toCtrl[0] == v1Set3);
  toCtrl.clear();
  toHost.clear();
  const uint8_t cc2036Ok[8] = {0x04, 0x0e, 0x05, 0x01, 0x36, 0x20, 0x00, 0x02};
  assert(shim.forwardRealRx(cc2036Ok, sizeof(cc2036Ok), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == 8u);
  assert(toHost.empty() && shim.hasTxWork());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && toCtrl[0][1] == 0x35u && toCtrl[0][4] == 0x03u);
  toCtrl.clear();
  const uint8_t cc2035Fail[7] = {0x04, 0x0e, 0x04, 0x02, 0x35, 0x20, 0x12};
  assert(shim.forwardRealRx(cc2035Fail, sizeof(cc2035Fail), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == 7u);
  assert((toHost == std::vector<uint8_t>{0x04, 0x0e, 0x05, 0x02, 0x36, 0x20, 0x12, 0x02}));
  assert((shim.advSetRandAppliedMask & (1u << 3)) == 0u);
  toHost.clear();

  // Failed 0x203c (0x0c Command Disallowed) keeps set 3 created; succeeded 0x203c clears it.
  txIn.push({0x01, 0x3c, 0x20, 0x01, 0x03});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  toCtrl.clear();
  const uint8_t cc203cFail[7] = {0x04, 0x0e, 0x04, 0x01, 0x3c, 0x20, 0x0c};
  assert(shim.forwardRealRx(cc203cFail, sizeof(cc203cFail), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert((shim.advSetCreatedMask & (1u << 3)) != 0u);
  txIn.push({0x01, 0x3c, 0x20, 0x01, 0x03});
  drainAllTx(shim, txIn, toCtrl, toHost);
  toCtrl.clear();
  const uint8_t cc203cOk[7] = {0x04, 0x0e, 0x04, 0x01, 0x3c, 0x20, 0x00};
  assert(shim.forwardRealRx(cc203cOk, sizeof(cc203cOk), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert((shim.advSetCreatedMask & (1u << 3)) == 0u);

  // Spec-compliant 0x2036 with only 0x2005 (no prior 0x2035 for handle 4) must not trigger unsolicited replay.
  txIn.push({0x01, 0x05, 0x20, 0x06, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xc0});
  drainAllTx(shim, txIn, toCtrl, toHost);
  const uint8_t cc2005Ok[] = {4, 0x0e, 4, 1, 5, 0x20, 0};
  assert(shim.forwardRealRx(cc2005Ok, sizeof(cc2005Ok), [](const uint8_t *, size_t n) { return n; }) == 7u);
  std::vector<uint8_t> v1Set4 = v1Set3;
  v1Set4[4 + 0] = 0x04;
  txIn.push(v1Set4.data(), v1Set4.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2u);
  toCtrl.clear();
  const uint64_t replaysBefore = shim.advRandReplayed;
  assert(shim.forwardRealRx(cc2036Ok, sizeof(cc2036Ok), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == 8u);
  assert(shim.advRandReplayed == replaysBefore);
  assert(toHost.size() == 8u && !shim.txPending());
  toHost.clear();

  // Keep the undecided physical reply across close so its tail cannot leak to the next client.
  txIn.push(v1Set4.data(), v1Set4.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  toCtrl.clear();
  // Feed first 4 bytes of an 8-byte CC into replyHold, then close session (resetSession).
  assert(shim.forwardRealRx(cc2036Ok, 4u, [](const uint8_t *, size_t n) { return n; }) == 4u);
  shim.resetSession();
  assert(shim.replyHoldLen == 4u && shim.rxFramer.pos == 0u);
  // Remaining 4 bytes of interrupted CC + fresh valid 7-byte CC must stay framed cleanly.
  uint8_t tailAndNext[11] = {
      cc2036Ok[4], cc2036Ok[5], cc2036Ok[6], cc2036Ok[7],
      0x04, 0x0e, 0x04, 0x01, 0x03, 0x0c, 0x00,
  };
  assert(shim.forwardRealRx(tailAndNext, sizeof(tailAndNext), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == sizeof(tailAndNext));
  assert(toHost == std::vector<uint8_t>(tailAndNext + 4, tailAndNext + sizeof tailAndNext));
  assert(shim.rxFramer.pos == 0u);
  toHost.clear();

  // Command Status (0x04 0x0f) for awaited AdvRandTrans (0x2036) or ScanTrans (0x2041) must clear
  // transaction state instead of wedging TX, and failed 0x2035 on a created set must not mutate masks.
  std::vector<uint8_t> v1Set5 = v1Set3;
  v1Set5[4 + 0] = 0x05;
  txIn.push(v1Set5.data(), v1Set5.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && shim.txPending());
  toCtrl.clear();
  const uint8_t cs2036Err[7] = {0x04, 0x0f, 0x04, 0x01, 0x01, 0x36, 0x20};
  assert(shim.forwardRealRx(cs2036Err, sizeof(cs2036Err), [&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  }) == sizeof(cs2036Err));
  assert(!shim.txPending() && toHost.size() == sizeof(cs2036Err));
  toHost.clear();

  // Created set 5: failed 0x2035 must not set advSetRandomMask / advSetRandCachedMask / advSetRandAppliedMask.
  txIn.push(v1Set5.data(), v1Set5.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2036Ok, sizeof(cc2036Ok), [](const uint8_t *, size_t n) { return n; }) == 8u);
  assert((shim.advSetCreatedMask & (1u << 5)) != 0u);
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x05, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xc5});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u);
  toCtrl.clear();
  const uint8_t cc2035Err[7] = {0x04, 0x0e, 0x04, 0x01, 0x35, 0x20, 0x12};
  assert(shim.forwardRealRx(cc2035Err, sizeof(cc2035Err), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert((shim.advSetRandomMask & (uint64_t(1) << 5)) == 0u);
  assert((shim.advSetRandCachedMask & (1u << 5)) == 0u);
  assert((shim.advSetRandAppliedMask & (1u << 5)) == 0u);

  // Command Status (0x04 0x0f) for awaited ScanTrans (0x2041) must complete SRS scan with error status.
  const uint8_t srsScan[15] = {0x01, 0xd0, 0xfd, 0x0b, 0x04, 0x01, 0x01, 0x01, 0x01, 0x00,
                               0x00, 0x20, 0x00, 0x10, 0x00};
  txIn.push(srsScan, sizeof(srsScan));
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1u && toCtrl[0][1] == 0x41u && toCtrl[0][2] == 0x20u);
  toCtrl.clear();
  const uint8_t cs2041Err[7] = {0x04, 0x0f, 0x04, 0x0c, 0x01, 0x41, 0x20};
  assert(shim.forwardRealRx(cs2041Err, sizeof(cs2041Err), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert(!shim.txPending());
  shim.drainRx([&](const uint8_t *p, size_t n) {
    toHost.insert(toHost.end(), p, p + n);
    return n;
  });
  assert(toHost.size() == 9u && toHost[4] == 0xd0u && toHost[5] == 0xfdu && toHost[6] == 0x0cu);
  toHost.clear();

  // Pipelined 0x2035 / 0x203c on created sets (FIFO order) and Command Status (0x0f) rejection.
  std::vector<uint8_t> v1Set6 = v1Set3;
  v1Set6[4 + 0] = 0x06;
  txIn.push(v1Set6.data(), v1Set6.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  toCtrl.clear();
  assert(shim.forwardRealRx(cc2036Ok, sizeof(cc2036Ok), [](const uint8_t *, size_t n) { return n; }) == 8u);
  assert((shim.advSetCreatedMask & (1u << 5)) != 0u && (shim.advSetCreatedMask & (1u << 6)) != 0u);

  // Pipeline two 0x2035 commands (set 5 then set 6); first succeeds, second fails with Command Status 0x0f.
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x05, 0xc2, 0x00, 0x00, 0x00, 0x05, 0x55});
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x06, 0xc2, 0x00, 0x00, 0x00, 0x06, 0x66});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2u);
  toCtrl.clear();
  const uint8_t cc2035Ok2[7] = {0x04, 0x0e, 0x04, 0x02, 0x35, 0x20, 0x00};
  const uint8_t cs2035Err[7] = {0x04, 0x0f, 0x04, 0x12, 0x02, 0x35, 0x20};
  assert(shim.forwardRealRx(cc2035Ok2, sizeof(cc2035Ok2), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert(shim.forwardRealRx(cs2035Err, sizeof(cs2035Err), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert((shim.advSetRandAppliedMask & (1u << 5)) != 0u && shim.advSetRandAddr[5][5] == 0x55u);
  assert((shim.advSetRandAppliedMask & (1u << 6)) == 0u && (shim.advSetRandCachedMask & (1u << 6)) == 0u);
  assert(shim.pendingSetRandCount == 0u);

  // Pipelined out-of-range 0x2035(h=20) + created 0x2035(h=5): h=20 pushes a sentinel slot without
  // mutating advSetRandomMask, so its 0x42 CC pops only the sentinel and h=5 commits cleanly on status=0.
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x14, 0xc2, 0xaa, 0xbb, 0xcc, 0xdd, 0xee});
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x05, 0xc2, 0x00, 0x00, 0x00, 0x05, 0x77});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2u && shim.pendingSetRandCount == 2u);
  assert((shim.advSetRandomMask & (uint64_t(1) << 20)) == 0u);
  toCtrl.clear();
  const uint8_t cc2035Unknown[7] = {0x04, 0x0e, 0x04, 0x01, 0x35, 0x20, 0x42};
  assert(shim.forwardRealRx(cc2035Unknown, sizeof(cc2035Unknown), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert(shim.pendingSetRandCount == 1u && (shim.advSetRandomMask & (uint64_t(1) << 20)) == 0u);
  assert(shim.forwardRealRx(cc2035Ok2, sizeof(cc2035Ok2), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert(shim.pendingSetRandCount == 0u && shim.advSetRandAddr[5][5] == 0x77u);
  assert((shim.advSetRandAppliedMask & (1u << 5)) != 0u);

  // Pipeline two 0x203c removals (set 5 then set 6); first fails via Command Status 0x0f, second succeeds via CC.
  txIn.push({0x01, 0x3c, 0x20, 0x01, 0x05});
  txIn.push({0x01, 0x3c, 0x20, 0x01, 0x06});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2u);
  toCtrl.clear();
  const uint8_t cs203cErr[7] = {0x04, 0x0f, 0x04, 0x0c, 0x02, 0x3c, 0x20};
  assert(shim.forwardRealRx(cs203cErr, sizeof(cs203cErr), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert(shim.forwardRealRx(cc203cOk, sizeof(cc203cOk), [](const uint8_t *, size_t n) { return n; }) == 7u);
  assert((shim.advSetCreatedMask & (1u << 5)) != 0u);
  assert((shim.advSetCreatedMask & (1u << 6)) == 0u);
  assert(shim.pendingRemoveCount == 0u);

  // resetSession() preserves controller-side leScanActive (only HCI Reset 0x0c03 clears it).
  shim.leScanActive = true;
  shim.resetSession();
  assert(shim.leScanActive);
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(!shim.leScanActive);
  toCtrl.clear();
}

}  // namespace

int main()
{
  testVscAndRxFramerAcrossSessions();
  testLeRandomAddressCompletion();
  testLeOwnAddressSanitization();
  testOversizedUnknownDropAndA2dpReassembly();
  testCvsdCadence();
  testHfpScoVscRoutingAndFraming();
  testVoiceLinkCommands();
  testLeAclPacketBoundarySanitization();
  testLeEventMaskAndLinkReadySynthesis();
  testPlacementNewAndPassiveBle50();
  testSrsAtomicScanTranslation();
  testMissingScanReply();
  testParameterBacklog();
  testDirectParameterHandoff();
  testHeldScan();
  testRepliesBehindAcl();
  testLateTranslatedReplies();
  testTimeoutWithFullRx();
  testRecoveryBoundaries();
  testCloseWhileOnWire();
  testDirectReplyOwnership();
  testOrdinaryResetHandoff();
  testOrphanReset();
  testResetBehindFrames();
  testRecoveryDeadline();
  testRecoveryBackpressure();
  testExtAdvSetRandDeferredReplay();
  std::puts("hci_shim: Broadcom VSCs, SRS atomic scan translation, deferred ExtAdv rand-addr replay, continuous RX framer, LE address/mask/PB sanitization, ready events, HFP/SCO routing, oversized drop and A2DP MTU PASS");
  return 0;
}
