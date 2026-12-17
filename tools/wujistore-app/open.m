// Launch a SpringBoard-registered app from wujistored's root context.
// usage: wuji-appopen BUNDLE_ID
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#include <stdio.h>

int main(int argc, const char **argv)
{
	@autoreleasepool {
		if (argc != 2) {
			fprintf(stderr, "usage: wuji-appopen BUNDLE_ID\n");
			return 2;
		}
		dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
		Class cls = objc_getClass("LSApplicationWorkspace");
		id workspace = [cls respondsToSelector:@selector(defaultWorkspace)]
		    ? ((id (*)(id, SEL))objc_msgSend)(cls, sel_registerName("defaultWorkspace"))
		    : nil;
		SEL open = sel_registerName("openApplicationWithBundleID:");
		if (workspace == nil || ![workspace respondsToSelector:open]) {
			fprintf(stderr, "LSApplicationWorkspace openApplicationWithBundleID: unavailable\n");
			return 3;
		}
		BOOL ok = ((BOOL (*)(id, SEL, id))objc_msgSend)(workspace, open, @(argv[1]));
		printf("%s\n", ok ? "opened" : "not-opened");
		return ok ? 0 : 1;
	}
}
