#!/bin/bash
# Build WujiStore.app from ios-hyper's storepages.m for wuji's AppSync.
# usage: tools/wujistore-app/build.sh [OUTPUT_DIR]
# ios-hyper source defaults to ../refs/ios-hyper/components/store/storepages.m.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
WORKSPACE=$(cd "$ROOT/.." && pwd)
SOURCE=${WUJI_STOREPAGES_SOURCE:-$WORKSPACE/refs/ios-hyper/components/store/storepages.m}
OUT=${1:-$WORKSPACE/build-state/wujistore-app}
[ -f "$SOURCE" ] || { echo "missing storepages source: $SOURCE" >&2; exit 1; }
rm -rf "$OUT"
mkdir -p "$OUT/WujiStore.app" "$OUT/src"

# Run as our standalone app, not as a dylib inside App Store. The source already
# builds its own native five-tab UITabBarController (all83) and is self-contained.
# Use the storefront of the signed-in ipatool account when the device knows it;
# fall back to the iPad region. Override locally with a WujiStoreCountry default.
python3 - "$SOURCE" "$OUT/src/storepages.m" <<'PY'
import sys
from pathlib import Path
src = Path(sys.argv[1]).read_text()
old = 'if (strcmp(getprogname(), "AppStore") != 0) {'
new = 'if (strcmp(getprogname(), "WujiStore") != 0) {'
assert src.count(old) == 1, 'storepages constructor changed upstream'
src = src.replace(old, new)
old = 'static NSString *const kStoreCountry = @"ch";'
new = r'''static NSString *wuji_store_country(void)
{
	static NSString *country;
	if (country != nil) {
		return country;
	}
	NSMutableURLRequest *request = [NSMutableURLRequest
	    requestWithURL:[NSURL URLWithString:@"http://127.0.0.1:8099/api/storefront"]];
	request.timeoutInterval = 1.5;
	NSData *data = [NSURLConnection sendSynchronousRequest:request returningResponse:nil error:nil];
	id root = data != nil ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
	country = [root isKindOfClass:[NSDictionary class]] ? [root[@"country"] lowercaseString] : nil;
	if (country.length == 0) {
		country = [NSUserDefaults.standardUserDefaults stringForKey:@"WujiStoreCountry"];
	}
	if (country.length == 0) {
		country = [[NSLocale currentLocale].countryCode lowercaseString];
	}
	if (country.length == 0) {
		country = @"us";
	}
	return country;
}
#define kStoreCountry wuji_store_country()'''
assert src.count(old) == 1, 'storepages country line changed upstream'
src = src.replace(old, new)
# A standalone app is sandboxed and cannot connect to the LaunchDaemon's
# /var/run Unix socket. Use the same newline protocol over loopback TCP.
old = '''		int s = socket(AF_UNIX, SOCK_STREAM, 0);
		struct sockaddr_un a = { 0 };
		a.sun_family = AF_UNIX;
		strlcpy(a.sun_path, INSTALLER_SOCKET, sizeof(a.sun_path));'''
new = '''		int s = socket(AF_INET, SOCK_STREAM, 0);
		struct sockaddr_in a = { 0 };
		a.sin_family = AF_INET;
		a.sin_port = htons(8098);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);'''
assert src.count(old) == 2, 'storepages installer socket blocks changed upstream'
src = src.replace(old, new)
# Also put the storepages log on stderr: idevicedebug run shows it on the host
# while the LaunchDaemon/serial capture cannot see the app's /dev/console writes.
old = '(void)write(fd, c, strlen(c));'
new = '(void)write(fd, c, strlen(c));\n\t\tNSLog(@"[WujiStore] %@", s);\n\t\tfprintf(stderr, "%s", c);'
assert src.count(old) == 1, 'storepages say write changed upstream'
src = src.replace(old, new)
Path(sys.argv[2]).write_text(src)
PY

SDK=$(xcrun --sdk iphoneos --show-sdk-path)
CC=$(xcrun --sdk iphoneos --find clang)
"$CC" -fobjc-arc -Os -target arm64-apple-ios15.0 -isysroot "$SDK" -include stdio.h \
    -include netinet/in.h -include arpa/inet.h \
    -Wno-deprecated-declarations -Wno-unused-function \
    -framework UIKit -framework Foundation -framework QuartzCore -framework CoreGraphics \
    -o "$OUT/WujiStore.app/WujiStore" "$OUT/src/storepages.m" "$HERE/main.m"
cp "$HERE/Info.plist" "$OUT/WujiStore.app/Info.plist"
codesign --force --sign - --entitlements "$HERE/entitlements.plist" "$OUT/WujiStore.app"
codesign --verify --strict "$OUT/WujiStore.app"
"$CC" -fobjc-arc -Os -target arm64-apple-ios15.0 -isysroot "$SDK" \
    -framework Foundation -o "$OUT/wuji-appopen" "$HERE/open.m"
codesign --force --sign - "$OUT/wuji-appopen"
codesign --verify --strict "$OUT/wuji-appopen"
(cd "$OUT" && rm -rf Payload WujiStore.ipa && mkdir -p Payload && cp -R WujiStore.app Payload/ &&
    zip -qr WujiStore.ipa Payload)
echo "$OUT/WujiStore.ipa"
