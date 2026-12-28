#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the WCN7860 board constants used by the two kexts."""
import argparse
import json
import re
import tomllib
from pathlib import Path


def digest(text):
    raw = bytes.fromhex(text)
    if len(raw) != 32:
        raise ValueError("expected a SHA-256 digest")
    return "{" + ", ".join(f"0x{v:02x}" for v in raw) + "}"


def mac_bytes(text):
    raw = bytes.fromhex(text)
    if len(raw) != 6:
        raise ValueError("expected a 6-byte MAC address")
    return "{" + ", ".join(f"0x{v:02x}" for v in raw) + "}"


def generate(board):
    wifi = board["wifi"]
    lines = ["/* SPDX-License-Identifier: BSD-2-Clause-Patent */", "#pragma once"]
    for name in ("wlan_en", "sw_ctrl", "perst", "clkreq", "wake"):
        lines.append(f"#define PIANO_WIFI_{name.upper()} {int(wifi[name])}")
    sid, gpio = wifi["bt_en"]
    lines.extend([f"#define PIANO_WIFI_BT_SID {sid}",
                  f"#define PIANO_WIFI_BT_PAGE {0x88 + gpio - 1}"])
    bt_nvm_bid = int(wifi.get("bt_nvm_board_id", 0))
    if not 0 <= bt_nvm_bid <= 0xffff:
        raise ValueError(f"invalid bt_nvm_board_id {bt_nvm_bid:#x}")
    lines.append(f"#define PIANO_WIFI_BT_NVM_BOARD_ID 0x{bt_nvm_bid:04x}u")
    chosen_bytes = board.get("adt", {}).get("chosen", {}).get("bytes", {})
    placeholder_mac = chosen_bytes.get("mac-address-wifi0", "025049414e01")
    lines.append("#define PIANO_WIFI_PLACEHOLDER_MAC " + mac_bytes(placeholder_mac))
    supplies = ("vddio", "vddio1p2", "vddaon", "vdddig", "vddrfa1p2", "vddrfa1p8", "vdda-phy", "vdda-pll")
    rails = {r["supply"]: r for r in wifi["rails"]}
    if len(rails) != len(supplies) or len(wifi["rails"]) != len(supplies):
        raise ValueError("expected six PMU and two PHY rails")
    rows = []
    for index, supply in enumerate(supplies):
        r = rails[supply]
        resource = r["resource"]
        match = re.fullmatch(r"(ldo|smp)([a-p])([1-9][0-9]*)", resource)
        if not match:
            raise ValueError(f"invalid cmd-db regulator name {resource}")
        kind, pmic, number = match.groups()
        sid = ord(pmic) - ord("a")
        order = index + 1 if index < 6 else 0
        fields = [json.dumps(supply), json.dumps(r["regulator"]), json.dumps(resource), sid,
                  number if kind == "smp" else 0, number if kind == "ldo" else 0,
                  order, r["min_mv"], r["max_mv"], {"lpm": 4, "hpm": 7}[r["initial_mode"]]]
        rows.append("    X(" + ", ".join(map(str, fields)) + ")")
    lines.append("#define PIANO_WIFI_RAILS(X) " + "\\\n" + " \\\n".join(rows))
    files = {f["name"]: f for f in wifi["firmware"]}
    required = {"amss20.bin", "phy_ucode20.elf", "aux_ucode20.elf", "bdwlan.elf", "regdb.bin", "qdss_trace_config_v2.cfg"}
    missing = required.difference(files)
    if missing:
        raise ValueError("missing WCN7860 firmware: " + ", ".join(sorted(missing)))
    if len(files) != len(wifi["firmware"]):
        raise ValueError("duplicate WCN7860 firmware member")
    # The first member is fragmented. The final upload carries all other board entries.
    names = ["amss20.bin", *(name for name in files if name != "amss20.bin")]
    lines.append(f"#define PIANO_WIFI_AMSS_SIZE {files['amss20.bin']['size']}")
    lines.append("#define PIANO_WIFI_AMSS_DIGEST " + digest(files["amss20.bin"]["sha256"]))
    lines.append("#define PIANO_WIFI_SBL_DIGEST " + digest(files["amss20.bin"]["sbl_sha256"]))
    stock = tomllib.loads((Path(__file__).resolve().parents[3] / "pins/stock-piano.toml").read_text())
    limits = {Path(r["output"]).name: (r["min_bytes"], r["max_bytes"]) for r in stock["firmware"] if "ath12k" in r}
    images = ["    {" + f'{json.dumps(n)}, {files[n]["size"]}, {limits[n][0]}, {limits[n][1]}, {digest(files[n]["sha256"])}' + "},"
              for n in names]
    lines.append("#define PIANO_WIFI_IMAGES " + "\\\n" + " \\\n".join(images))
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    parser.add_argument("header", type=Path)
    args = parser.parse_args()
    args.header.parent.mkdir(parents=True, exist_ok=True)
    args.header.write_text(generate(tomllib.loads(args.board.read_text())))
