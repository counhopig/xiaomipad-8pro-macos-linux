# SPDX-License-Identifier: BSD-2-Clause-Patent
# make -f path/to/nat.mk [SDK=/path/to/MacOSX26.1.sdk]
src := $(dir $(lastword $(MAKEFILE_LIST)))
sources := $(addprefix $(src),launch.c nat.c frame.c dhcp.c udp.c dns.c tcp.c)
flags := -std=c11 -Wall -Wextra -Werror $(CFLAGS)

gh-nat: $(sources) $(src)nat.h
ifdef SDK
	$(CC) $(flags) -target arm64e-apple-macos14.0 -isysroot $(SDK) -c $(sources)
	aarch64-apple-darwin-ld -arch arm64e -platform_version macos 14.0 26.1 \
	    -syslibroot $(SDK) -o $@ $(notdir $(sources:.c=.o)) -lSystem -lresolv
else
	$(CC) $(flags) $(sources) $(LDFLAGS) -lresolv -o $@
endif
