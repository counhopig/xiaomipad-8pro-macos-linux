# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure kernel-collection linker hooks shared by collection.py and kc-build273.py."""
from pathlib import Path

TOPCASE = 'com.apple.driver.AppleTopCaseDriverV2'
MT_DRIVER = 'com.apple.driver.AppleTopCaseHIDEventDriver'
MT_RULE = 'Magic Trackpad USB macOS Event Driver - TopCase - 613'
KEYBOARD = 'org.piano.driver.PianoKeyboard'
COVER_RULE = 'PianoCoverMultitouch'
MULTITOUCH = 'com.apple.driver.AppleMultitouchDriver'

SANDBOX = 'com.apple.security.sandbox'
SANDBOX_SYSCTLBYNAME = '_k27_sandbox_sysctlbyname'


def _defined_kernel_symbols(kc, names):
    old = kc.macho('com.apple.kernel')
    return {value for name, kind, sect, desc, value in kc.symbols(old)
            if name in names and (kind & 0x0e) == 0x0e and not (kind & 0xe0)}


def _bundle_ranges(kc, bundle):
    return [(s['va'], s['va'] + s['size']) for s in kc.macho(bundle)['segments']
            if s['size'] and s['name'] != '__LINKEDIT']


def _in_ranges(va, ranges):
    return any(low <= va < high for low, high in ranges)


def sandbox_sysctlbyname_slot(kc):
    """Locate com.apple.security.sandbox's sole chained pointer to _sysctlbyname."""
    targets = _defined_kernel_symbols(kc, {'_sysctlbyname', '_kernel_sysctlbyname'})
    if not targets:
        raise ValueError('com.apple.kernel does not define _sysctlbyname')
    sandbox = _bundle_ranges(kc, SANDBOX)
    sites = [site for site, value, target, *_ in kc.chained_sites()
             if target in targets and _in_ranges(site, sandbox)]
    if len(sites) != 1:
        raise ValueError(f'{SANDBOX} has {len(sites)} pointers to _sysctlbyname, expected one')
    print(f'Sandbox _sysctlbyname slot {sites[0]:#x} -> {SANDBOX_SYSCTLBYNAME}')
    return sites[0]


def extra_rebinds(path, fileset_kc):
    kc = fileset_kc.Kernelcache(Path(path).read_bytes())
    return [(sandbox_sysctlbyname_slot(kc), SANDBOX_SYSCTLBYNAME)]


def add_cover_trackpad(bundles):
    """Keep the donor's parser and preferences, scoping mechanical clicks to the removable cover."""
    by_id = {b['CFBundleIdentifier']: b for b in bundles}
    if KEYBOARD not in by_id:
        return
    rules = by_id[TOPCASE]['IOKitPersonalities']
    stock = rules[MT_RULE]
    rules[COVER_RULE] = dict(stock, IOParentMatch={'IOProviderClass': 'PianoKeyboardMT'},
                             IOProbeScore=stock.get('IOProbeScore', 0) + 1,
                             DefaultMultitouchProperties=dict(stock['DefaultMultitouchProperties'],
                                                              ForceSupported=False, ActuationSupported=False))
