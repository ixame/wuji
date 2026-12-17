// Launch a SpringBoard-registered app from wujistored's root context.
// usage: wuji-appopen BUNDLE_ID
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import <dispatch/dispatch.h>
#import <mach/mach.h>
#include <stdio.h>

int main(int argc, const char **argv)
{
	@autoreleasepool {
		if (argc != 2) {
			fprintf(stderr, "usage: wuji-appopen BUNDLE_ID\n");
			return 2;
		}
		dlopen("/System/Library/PrivateFrameworks/FrontBoardServices.framework/FrontBoardServices", RTLD_NOW);
		dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
		Class systemServiceClass = objc_getClass("FBSSystemService");
		if (systemServiceClass != nil) {
			id service = ((id (*)(id, SEL))objc_msgSend)(systemServiceClass, sel_registerName("alloc"));
			service = ((id (*)(id, SEL))objc_msgSend)(service, sel_registerName("init"));
			SEL openWithResult = sel_registerName("openApplication:options:clientPort:withResult:");
			void *keySymbol = dlsym(RTLD_DEFAULT, "FBSOpenApplicationOptionKeyUnlockDevice");
			NSString *unlockKey = keySymbol != NULL
			    ? *(__unsafe_unretained NSString **)keySymbol
			    : @"FBSOpenApplicationOptionKeyUnlockDevice";
			NSDictionary *options = @{ unlockKey : @YES };
			mach_port_t port = ((mach_port_t (*)(id, SEL))objc_msgSend)(
			    service, sel_registerName("createClientPort"));
			if ([service respondsToSelector:openWithResult] && port != MACH_PORT_NULL) {
				dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
				__block NSError *openError = nil;
				((void (*)(id, SEL, id, id, mach_port_t, id))objc_msgSend)(service, openWithResult,
				    @(argv[1]), options, port, ^(NSError *error) {
					    openError = error;
					    dispatch_semaphore_signal(semaphore);
				    });
				long timedOut = dispatch_semaphore_wait(semaphore,
				    dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC));
				if (!timedOut && openError == nil) {
					printf("opened\n");
					return 0;
				}
				if (openError != nil) {
					fprintf(stderr, "open error: %s\n",
					    openError.localizedDescription.UTF8String ?: "unknown");
				} else {
					fprintf(stderr, "open timed out\n");
				}
			}
		}
		fprintf(stderr, "FBSSystemService unavailable, falling back to LSApplicationWorkspace\n");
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
