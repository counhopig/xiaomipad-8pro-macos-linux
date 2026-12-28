/* SPDX-License-Identifier: MIT */
/* FIPS vectors, the driver's gen80000 pins, and a real pinned image when one is given (path, sha256); host file read only.
 * host-test: NativeAdrenoSha256.cpp NativeAdrenoFirmware.cpp */
#include "XnuMemoryFixture.h"
#include "NativeAdrenoFirmware.h"
#include "../../../piano/StockFirmware.h"
#include "NativeAdrenoSha256.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
static int hex(const char *text,uint8_t *out,size_t bytes)
{
    if(std::strlen(text)!=bytes*2)return 1;
    for(size_t i=0;i<bytes;++i) {
        unsigned value=0;
        if(std::sscanf(text+2*i,"%2x",&value)!=1)return 1;
        out[i]=uint8_t(value);
    }
    return 0;
}
static void expect(const char *label,const char *message,const char *wanted)
{
    uint8_t digest[32],expected[32];
    NativeAdrenoSha256::hash(reinterpret_cast<const uint8_t *>(message),message?std::strlen(message):0,digest);
    CHECK(hex(wanted,expected,32)==0);
    if(std::memcmp(digest,expected,32)) {
        std::fprintf(stderr,"vector %s mismatch\n",label);
        std::exit(1);
    }
}
int main(int argc,char **argv)
{
    uint8_t digest[32];
    NativeAdrenoSha256::hash(nullptr,0,digest);
    uint8_t empty[32];
    CHECK(hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",empty,32)==0);
    CHECK(std::memcmp(digest,empty,32)==0);
    expect("abc","abc","ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    expect("two-block","abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    {
        std::vector<uint8_t> million(1000000,uint8_t('a'));
        NativeAdrenoSha256::hash(million.data(),million.size(),digest);
        CHECK(hex("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",empty,32)==0);
        CHECK(std::memcmp(digest,empty,32)==0);
    }
    /* The board profile is the sole authority for the images presented to S0.
     * Exercise every rule without proprietary inputs, including an empty or truncated image. */
    const auto &pins=piano_stock_firmware::kFiles;
    const auto &os4=piano_stock_firmware::kFilesOS4;
    const char *expected[]={
        "1ad8175e6cd01ea76c64d20b83600038c52dd29844b48d57b11b769b038863a5",
        "9c8f009bea112d7c06dd2ccb67e889999459e53b92f0f4859f5ea0db067ad6b5",
        "f04cb97e1e629b9003a26c5670b8f7e5b7bfeca95d35b2abd581fd8672efed20",
        "778b4a33227e5e57a9724522344d81fd78f598bdc8eb9457508fe598cdf1f485"};
    for(unsigned i=0;i<4;++i) {
        CHECK(hex(expected[i],digest,32)==0 && !std::memcmp(digest,os4[i].digest,32));
        CHECK(!std::strcmp(pins[i].name,os4[i].name));
    }
    static_assert(sizeof(pins)/sizeof(pins[0])==4);
    for(const auto &profile:{&pins,&os4}) for(const auto &pin:*profile) {
        CHECK(pin.length>1);
        CHECK(std::strncmp(pin.name,"gen80000_",9)==0);
        for(const auto &other:*profile) {
            if(&other==&pin)continue;
            CHECK(std::strcmp(other.name,pin.name));
            CHECK(std::memcmp(other.digest,pin.digest,32));
        }
        NativeAdrenoFirmwareRules rules={pin.length,{}};
        std::memcpy(rules.sha256,pin.digest,32);
        NativeAdrenoFirmwareView view{};
        const uint8_t zero[1]={0};
        CHECK(NativeAdrenoFirmware::validate(zero,0,&rules,&view)==kIOReturnBadArgument && !view.bytes);
        CHECK(NativeAdrenoFirmware::validate(zero,1,&rules,&view)==kIOReturnBadArgument && !view.bytes);
        std::vector<uint8_t> wrong(pin.length);
        CHECK(NativeAdrenoFirmware::validate(wrong.data(),wrong.size(),&rules,&view)==kIOReturnIOError);
        CHECK(!view.bytes && !view.length);
    }
    /* Real firmware: exact length and the given digest, the driver's pin for that file, then refusals. */
    if(argc==3) {
        FILE *file=std::fopen(argv[1],"rb");
        CHECK(file);
        CHECK(std::fseek(file,0,SEEK_END)==0);
        const long size=std::ftell(file);
        CHECK(size>0);
        CHECK(std::fseek(file,0,SEEK_SET)==0);
        std::vector<uint8_t> image(static_cast<size_t>(size));
        CHECK(std::fread(image.data(),1,image.size(),file)==image.size());
        CHECK(std::fclose(file)==0);
        NativeAdrenoFirmwareRules rules{};
        rules.bytes=image.size();
        CHECK(hex(argv[2],rules.sha256,32)==0);
        NativeAdrenoFirmwareView view{};
        CHECK(NativeAdrenoFirmware::validate(image.data(),image.size(),&rules,&view)==kIOReturnSuccess);
        CHECK(view.bytes==image.data() && view.length==image.size());
        CHECK(!std::memcmp(view.sha256,rules.sha256,32));
        /* The file the runner names must be one the driver pins, with the same digest. */
        const char *base=std::strrchr(argv[1],'/');base=base?base+1:argv[1];
        const piano_stock_firmware::StockFirmwareFile *matched=nullptr;
        for(const auto &profile:{&pins,&os4}) for(const auto &pin:*profile)
            if(!std::strcmp(base,pin.name) && !std::memcmp(pin.digest,rules.sha256,32))matched=&pin;
        CHECK(matched);
        CHECK(matched->length==rules.bytes);
        CHECK(!std::memcmp(matched->digest,rules.sha256,32));
        NativeAdrenoFirmwareRules wrong_size=rules;
        wrong_size.bytes=image.size()-1;
        CHECK(NativeAdrenoFirmware::validate(image.data(),image.size(),&wrong_size,&view)==kIOReturnBadArgument);
        CHECK(!view.bytes);
        NativeAdrenoFirmwareRules wrong_hash=rules;
        wrong_hash.sha256[0]^=1;
        CHECK(NativeAdrenoFirmware::validate(image.data(),image.size(),&wrong_hash,&view)==kIOReturnIOError);
        CHECK(!view.bytes && !view.length);
        std::vector<uint8_t> corrupt=image;
        corrupt[corrupt.size()/2]^=1;
        CHECK(NativeAdrenoFirmware::validate(corrupt.data(),corrupt.size(),&rules,&view)==kIOReturnIOError);
        CHECK(!view.bytes && !view.length);
        CHECK(NativeAdrenoFirmware::validate(nullptr,image.size(),&rules,&view)==kIOReturnBadArgument);
        CHECK(NativeAdrenoFirmware::validate(image.data(),image.size(),nullptr,&view)==kIOReturnBadArgument);
        CHECK(NativeAdrenoFirmware::validate(image.data(),image.size(),&rules,nullptr)==kIOReturnBadArgument);
        CHECK(NativeAdrenoFirmware::validate(image.data(),0,&rules,&view)==kIOReturnBadArgument);
        /* The line the runner pins (run-host-tests.py) for every image. */
        std::printf("PASS: 4 FIPS vectors and the pinned GPU firmware (%ld bytes) validated, 6 malformed/limit refusals\n",
            static_cast<long>(image.size()));
    } else {
        std::printf("PASS: 4 FIPS vectors; no firmware path supplied\n");
    }
}
