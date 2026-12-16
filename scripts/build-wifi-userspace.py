#!/usr/bin/env python3
"""Stage the native supplicant and its launchd job for the existing Data addon.

ios27: the job joins the launchd cache (the runtime merges daemons/). macos27: the job is a plist of /Library/LaunchDaemons
(daemons_prefix in the report), which launchd loads itself, and the supplicant runs from /private/var/ngpu/bin.

wuji: UniXNU-sheng scripts/build-wifi-userspace.py (639d6a0) with two changes, nothing else:
  1. No firmware block. sheng's downloads the linux-firmware WCN7850 files; wuji's WCN7860 ("Peach v2") set exists only on the
     tablet and is staged by scripts/stage-wifi-firmware.py (never downloaded, never in git). firmware/ (and firmware_prefix in the
     report) appears only for the optional UNIXNU_WIFI_JOIN file below.
  2. The component is the Ath12kWifi checkout the board build uses (--component, default UNIXNU_ATH12K or the UniXNU feed whose HEAD is
     the feeds.toml pin) instead of sheng's drivers/Ath12kWifi submodule. wuji's patches/Ath12kWifi touch only the kernel side
     (ath12k), not userspace/ or the supplicant sources.
The supplicant itself, its signature, entitlement, configuration and launchd job are sheng's byte for byte."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parents[1]


def feed_component():
    pin = re.search(r'name = "Ath12kWifi"[^\[]*?commit = "([0-9a-f]{40})"', (root / "feeds.toml").read_text(), re.S).group(1)
    for candidate in sorted((root.parent / "UniXNU/out/feeds").glob("Ath12kWifi-*")):
        head = subprocess.run(["git", "-C", candidate, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        if head == pin:
            return candidate
    raise SystemExit(f"no Ath12kWifi checkout at {pin} under ../UniXNU/out/feeds (run the board build once, or pass --component)")


parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("output", type=Path)
parser.add_argument("target", choices=("ios27", "macos27"))
parser.add_argument("--component", type=Path, default=Path(os.environ["UNIXNU_ATH12K"]) if os.environ.get("UNIXNU_ATH12K") else None)
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)
(out / "report.json").unlink(missing_ok=True)
component = (args.component or feed_component()).resolve()
firmware_prefix = re.search(r'^#define SHENG_WIFI_FIRMWARE_PREFIX "([^"]+)"$',
    (root / "package/WifiFirmware.h").read_text(), re.M).group(1)
shutil.rmtree(out / 'firmware', ignore_errors=True)
# Unattended testing only: UNIXNU_WIFI_JOIN names a local file (network name on the first line, key on the second) that goes to the
# firmware directory as join.txt; with the kernel argument wifi-aj=1 the board joins that network by itself (WifiNet.cpp autoJoin).
# Never set for a release: the file holds a network key. wuji: never commit it and never derive it from the Android saved networks;
# a scan-only probe uses a name no access point has and an empty second line.
join = os.environ.get("UNIXNU_WIFI_JOIN")
if join:
    (out / 'firmware').mkdir()
    (out / 'firmware' / 'join.txt').write_bytes(Path(join).read_bytes())
macos = args.target == "macos27"
supplicant_target = "macos" if macos else "ios"
subprocess.run([sys.executable, component / "tools/build-supplicant.py", "--target", supplicant_target], check=True)
for name in ("bin", "etc/wifi", "daemons"):
    (out / name).mkdir(parents=True, exist_ok=True)
binary = out / "bin/unixnu-wpa_supplicant"
shutil.copy2(component / f"out/wpa-{supplicant_target}/bin/wpa_supplicant", binary)
binary.chmod(0o755)
entitlements = out / "entitlements.plist"
# iOS puts a daemon without this entitlement in a container; macOS has no containers for root daemons.
entitlements.write_bytes(plistlib.dumps({} if macos else {"com.apple.private.security.no-container": True}))
subprocess.run(["codesign", "--force", "--sign", "-", "--pagesize", "4096", "--identifier",
    "org.unixnu.wifi.supplicant", "--entitlements", entitlements, binary], check=True)
subprocess.run(["codesign", "--verify", "--strict", binary], check=True)
detail = subprocess.run(["codesign", "--display", "--verbose=4", binary], check=True,
                        capture_output=True, text=True).stderr
match = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
if not match: raise SystemExit("signed supplicant has no CDHash")
(out / "etc/wifi/wpa_supplicant.conf").write_text("# Networks arrive from the native Wi-Fi control channel.\nap_scan=1\n")
job = {"Label": "org.unixnu.wifi.supplicant", "ProgramArguments": [
    "/private/var/ngpu/bin/unixnu-wpa_supplicant" if macos else "/usr/libexec/unixnu-wpa_supplicant", "-Dsheng", "-ien0",
    "-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf", "-q", "-s"],
    "RunAtLoad": True, "KeepAlive": True, "ThrottleInterval": 3, "UserName": "root",
    "Umask": 0o77, "ProcessType": "Interactive"}
# -s: warnings and errors go to syslog, so logd keeps them in its bounded store; no log file grows on Data.
(out / "daemons/org.unixnu.wifi.supplicant.plist").write_bytes(plistlib.dumps(job))
files = [path for name in ("bin", "etc/wifi", "daemons", "firmware") for path in sorted((out / name).rglob("*")) if path.is_file()]
(out / "report.json").write_text(json.dumps({"built": True, "target": args.target,
    "cdhash": match[1], "hardware_verified": False, **({"firmware_prefix": firmware_prefix} if join else {}),
    "daemons_prefix": "Library/LaunchDaemons" if macos else "daemons",
    "files": {str(path.relative_to(out)): hashlib.sha256(path.read_bytes()).hexdigest() for path in files},
    "supplicant": json.loads((component / f"out/wpa-{supplicant_target}/report.json").read_text())}, indent=2) + "\n")
print(f"staged signed native Wi-Fi service: {out}; CDHash {match[1]}")
