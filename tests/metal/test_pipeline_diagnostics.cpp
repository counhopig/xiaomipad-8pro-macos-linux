// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

static std::string gLoaderPath;
static bool diagnostics, failOpen, missing;
static int opens, closes, lookups, first, second;
static thread_local int calls;
static bool diagOn() { return diagnostics; }
static void render(bool);
static void program(uint32_t *,uint32_t *) { ++calls; }

enum { RTLD_NOW=1, RTLD_NOLOAD=2 };
static void *fakeOpen(const char *name,int mode) {
    assert(mode==(RTLD_NOW|RTLD_NOLOAD) && !strcmp(name,"turnip"));
    ++opens;
    if(failOpen)return nullptr;
    if(opens==2) {
        // Both have seen the cold state. Finish the second first, so even
        // the old conflicting writes are ordered by join in this test.
        std::thread([]{
            render(true);
            assert(calls==!missing);
        }).join();
        return &first;
    }
    return &second;
}
static void *fakeSymbol(void *h,const char *name) {
    ++lookups;
    assert(h==&second && !strcmp(name,"tu_darwin_last_program"));
    return missing ? nullptr : reinterpret_cast<void *>(&program);
}
[[maybe_unused]] static int fakeClose(void *h) {
    assert(h==&first);
    ++closes;
    return 0;
}

static const char *libraryText();
static const char *renderText();
static void checkText(const char *expected) {
    assert(!strcmp(renderText(),expected));
    assert(!strcmp(libraryText(),expected));
}
// Pause during each write. The diagnostic read finishes before the next byte.
static void writeText(char *out,const char *text,size_t size) {
    assert(strlen(text)<size);
    *out=*text;
    std::thread(checkText,"untried").join();
    strcpy(out+1,text+1);
}
static void writeVersion(char *out,size_t size,const char *format,unsigned long version) {
    char data[32];
    assert(!strcmp(format,"%lu"));
    snprintf(data,sizeof data,"%lu",version);
    writeText(out,data,size);
}

#define dlopen fakeOpen
#define dlsym fakeSymbol
#define dlclose fakeClose
#define snprintf writeVersion
#define strlcpy writeText
#include "pipeline_diagnostics.inc"

int main(int argc,char **argv) {
    assert(argc==2);
    if(!strcmp(argv[1],"compiler")) {
        checkText("untried");
        publishVersion(32023);
        checkText("32023");
        return 0;
    }
    missing=!strcmp(argv[1],"missing");
    diagnostics=true;
    render(true);
    gLoaderPath="turnip";
    render(false);
    diagnostics=false;
    render(true);
    assert(!opens);
    diagnostics=true;
    failOpen=true;
    render(true);
    assert(opens==1 && !lookups && !calls);
    failOpen=false;
    render(true);
    render(true);
    assert(opens==3 && closes==1 && lookups==1);
    assert(calls==(missing?0:2));
}
