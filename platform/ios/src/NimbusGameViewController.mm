#import "NimbusGameViewController.h"
#import <QuartzCore/QuartzCore.h>

#import "NimbusEngineHost.h"
#import "NimbusGameLibrary.h"

@interface NimbusGameViewController ()
@property (nonatomic, strong) NimbusLaunchPlan *plan;
@property (nonatomic, strong) UIWindow *overlayWindow;
@property (nonatomic, assign) BOOL started;
@end

@implementation NimbusGameViewController

- (instancetype)initWithPlan:(NimbusLaunchPlan *)plan {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _plan = plan;
        _started = NO;
        self.modalPresentationStyle = UIModalPresentationFullScreen;
    }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor blackColor];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (self.started) return;
    self.started = YES;

    [self showOverlay];
    [self runEngine];
    [self hideOverlay];
    [self finishAndDismiss];
}

- (void)showOverlay {
    UIWindowScene *scene = self.view.window.windowScene;
    if (!scene) return;
    UIWindow *win = [[UIWindow alloc] initWithWindowScene:scene];
    win.windowLevel = UIWindowLevelAlert + 10.0;
    win.backgroundColor = [UIColor clearColor];
    UIViewController *vc = [[UIViewController alloc] init];
    vc.view.backgroundColor = [UIColor clearColor];
    UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
    btn.frame = CGRectMake(0, 0, 56, 56);
    btn.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.55];
    btn.layer.cornerRadius = 28.0;
    [btn setTitle:@"≡" forState:UIControlStateNormal];
    [btn setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    btn.titleLabel.font = [UIFont systemFontOfSize:26.0 weight:UIFontWeightSemibold];
    [btn addTarget:self action:@selector(stopTapped:) forControlEvents:UIControlEventTouchUpInside];
    vc.view.frame = CGRectMake(0, 0, 56, 56);
    [vc.view addSubview:btn];
    win.rootViewController = vc;
    win.frame = CGRectMake(16, 32, 56, 56);
    win.hidden = NO;
    self.overlayWindow = win;
}

- (void)hideOverlay {
    if (self.overlayWindow) {
        self.overlayWindow.hidden = YES;
        self.overlayWindow = nil;
    }
}

- (void)stopTapped:(UIButton *)sender {
    sender.enabled = NO;
    [sender setTitle:@"…" forState:UIControlStateNormal];
    nimbus_ios_stop_engine();
}

- (void)runEngine {
    const char *engine = self.plan.engine.UTF8String;
    const int rc = nimbus_ios_run_engine(engine, self.plan.gamePath.UTF8String,
                                         self.plan.saveDir.UTF8String,
                                         self.plan.args.UTF8String);
    if (rc != 0) {
        NSLog(@"[NimbusVN] engine '%@' exited with code %d", self.plan.engine, rc);
    }
}

- (void)finishAndDismiss {
    UIWindow *launcherWindow = self.presentingViewController.view.window;
    UIViewController *presenter = self.presentingViewController;
    [self dismissViewControllerAnimated:YES completion:^{
        [launcherWindow makeKeyAndVisible];
    }];
    (void)presenter;
}

- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (BOOL)shouldAutorotate { return YES; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskAll; }

@end
