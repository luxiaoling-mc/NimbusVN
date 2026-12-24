#import "NimbusSceneDelegate.h"
#import "NimbusLauncherViewController.h"

@implementation NimbusSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)connectionOptions {
    (void)session;
    (void)connectionOptions;
    if (![scene isKindOfClass:[UIWindowScene class]]) return;
    UIWindowScene *windowScene = (UIWindowScene *)scene;
    self.window = [[UIWindow alloc] initWithWindowScene:windowScene];
    NimbusLauncherViewController *launcher = [[NimbusLauncherViewController alloc] init];
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:launcher];
    nav.navigationBar.barStyle = UIBarStyleBlack;
    nav.navigationBar.tintColor = [UIColor colorWithRed:0.38 green:0.65 blue:0.98 alpha:1.0];
    self.window.rootViewController = nav;
    [self.window makeKeyAndVisible];
}

@end
