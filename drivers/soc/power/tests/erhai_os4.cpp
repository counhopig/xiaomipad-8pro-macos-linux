// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual policy/codec against the OS4 sender ABI. Values on the
// firmware side are independent of the C headers used to build the requests.
#include <array>
#include <cassert>
#include <cstring>
#include "PianoCharging/PianoPower/ChargeContract.h"
#include "PianoCharging/PianoPower/ChargePolicy.h"
#include "PianoCharging/PianoPower/PianoMca.h"

using Request = std::array<uint8_t,276>;
using Reply = std::array<uint8_t,280>;

static Reply response(const Request &req) {
    Reply r{};
    assert(piano_contract_u32(req.data()) == 0x800a && piano_contract_u32(req.data()+4) == 1);
    memcpy(r.data(),req.data(),16);
    memcpy(r.data()+20,req.data()+16,4);
    return r;
}

static void readCycle() {
    PianoMca m{};
    piano_mca_init(&m,0,0);
    piano_mca_use_external_policy(&m,0,0,0);
    m.pd_mipps = 1;
    piano_mca_link(&m,1);
    for (unsigned i = 0; i < McaFields; ++i) {
        Request req{};
        assert(piano_mca_next(&m,req.data()) == req.size());
        assert(piano_contract_u32(req.data()+8) == 1);
        auto r = response(req);
        uint32_t v = 0;
        switch (piano_contract_u32(req.data()+12)) {
            case 0x20002: v = 5098000; break;
            case 0x20004: v = 394000; break;
            case 0x2000c: v = 11; break;
            case 0x2100d: v = 1; break;
            case 0x2100e: v = 2; break;
            case 0x21011: v = 1; break; // simulated read only, OS4 getter uses its cache
            case 0x21012: {
                uint32_t words[] = {3300,11000,3000,5000,5000,3000,9000,9000,3000};
                for (unsigned j = 0; j < 9; ++j) piano_contract_put32(r.data()+24+4*j,words[j]);
                v = words[0];
                break;
            }
            case 0x21016: v = 3; break;
            case 0x21021: assert(m.cursor == McaOtgPlugin); v = 0xffabcd01u; break;
            case 0x21022: assert(m.cursor == McaCcToggle); v = 0xffff0001u; break;
            case 0x21023: v = 2; break;
            default: break;
        }
        piano_contract_put32(r.data()+24,v);
        const int result = piano_mca_receive(&m,r.data(),r.size());
        if (result == McaCycleDone) break;
        assert(result == McaAnswer);
    }
    assert(m.cycles == 1 && m.value[McaPdState] == 2 && m.value[McaDataRole] == 1);
    assert(m.pdos == 3 && m.pdo[0][1] == 11000 && m.pdo[1][0] == 5000 && m.pdo[2][0] == 9000);
    assert(!m.pdo[6][0] && m.value[McaTypecMode] == 3 && m.value[McaSnkSrc] == 2);
    assert(m.value[McaPdVerified] == 1 && piano_mca_has(&m,McaCcToggle) && m.value[McaCcToggle] == 1);
    assert(piano_mca_has(&m,McaOtgPlugin) && m.value[McaOtgPlugin] == 1);
    assert(piano_mca_queue(&m,0x2008,500,4) != 0);
}

static void writeWord(uint32_t prop, uint32_t word, uint32_t id, uint32_t expected, bool late) {
    PianoMca m{};
    piano_mca_init(&m,1,1);
    piano_mca_use_external_policy(&m,0,1,0);
    assert(piano_mca_queue(&m,prop,word,4) == 0);
    Request req{}, wire{};
    assert(piano_mca_next(&m,req.data()) == req.size());
    uint32_t header[] = {0x800a,1,2,id,1,expected};
    for (unsigned i = 0; i < 6; ++i) piano_contract_put32(wire.data()+4*i,header[i]);
    assert(req == wire);
    auto r = response(req);
    piano_contract_put32(r.data()+12,id-1);
    assert(piano_mca_receive(&m,r.data(),r.size()) == McaIgnored);
    r = response(req);
    piano_contract_put32(r.data()+20,0); // same property, wrong serial
    assert(piano_mca_receive(&m,r.data(),r.size()) == McaIgnored);
    r = response(req);
    if (late) piano_mca_timeout(&m);
    else piano_contract_put32(r.data()+16,7);
    assert(piano_mca_receive(&m,r.data(),r.size()) == (late ? McaLateWritten : McaWritten));
    assert(m.last_property == id && m.last_value == expected && m.last_result == (late ? 0 : 7));
    assert(piano_mca_receive(&m,r.data(),r.size()) == McaIgnored);
}

int main() {
    readCycle();
    writeWord(PIANO_CHG_ICL,1500,0x2008,1500,false);
    writeWord(PIANO_CHG_FCC,500,0x2005,500,true);
    writeWord(PIANO_CHG_PD_FIXED,9000,0x21019,9000,true);
    writeWord(PIANO_CHG_PD_FIXED,5000,0x21019,5000,false);
    writeWord(PIANO_CHG_PPS,piano_charge_pps_word(9000,2000),0x21018,450u<<16|40u,false);
    uint8_t flag[] = {1,0,0,0};
    for (unsigned id : {0x2100e,0x21012}) assert(!piano_mca_aux_allowed(0,id,nullptr,4));
    for (unsigned id : {0x2100f,0x21013}) assert(piano_mca_aux_allowed(0,id,nullptr,4));
    assert(!piano_mca_aux_allowed(1,0x21010,flag,4));
    assert(piano_mca_aux_allowed(1,0x21011,flag,4));
    assert(!piano_mca_write_allowed(0x21018,9000,4));
}
