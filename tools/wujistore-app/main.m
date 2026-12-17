#import <UIKit/UIKit.h>

@interface WujiSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (strong, nonatomic) UIWindow *window;
@end

@implementation WujiSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)connectionOptions
{
	if (![scene isKindOfClass:[UIWindowScene class]]) {
		return;
	}
	self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	NSLog(@"[WujiStore] scene connected");
	UIViewController *root = [UIViewController new];
	root.view.backgroundColor = UIColor.systemBackgroundColor;
	self.window.rootViewController = root;
	[self.window makeKeyAndVisible];
}

@end

@interface WujiAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation WujiAppDelegate

- (UISceneConfiguration *)application:(UIApplication *)application
    configurationForConnectingSceneSession:(UISceneSession *)connectingSceneSession
                                   options:(UISceneConnectionOptions *)options
{
	UISceneConfiguration *configuration =
	    [[UISceneConfiguration alloc] initWithName:@"Default Configuration"
	                                  sessionRole:connectingSceneSession.role];
	configuration.delegateClass = [WujiSceneDelegate class];
	return configuration;
}

@end

int main(int argc, char *argv[])
{
	@autoreleasepool {
		return UIApplicationMain(argc, argv, nil, NSStringFromClass([WujiAppDelegate class]));
	}
}
