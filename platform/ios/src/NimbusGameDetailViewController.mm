#import "NimbusGameDetailViewController.h"
#import <QuartzCore/QuartzCore.h>

#import "NimbusGameLibrary.h"

@interface NimbusGameDetailViewController ()
@property (nonatomic, strong) NimbusGame *game;
@property (nonatomic, strong) NSMutableDictionary *config;
@property (nonatomic, strong) UISegmentedControl *engineControl;
@property (nonatomic, strong) UIStackView *optionsStack;
@property (nonatomic, strong) UISegmentedControl *backendControl;
@property (nonatomic, strong) UISegmentedControl *platformControl;
@property (nonatomic, strong) UITextField *startupField;
@property (nonatomic, strong) UITextField *argsField;
@property (nonatomic, strong) UITextField *tagsField;
@property (nonatomic, strong) UISwitch *isolatedSwitch;
@property (nonatomic, strong) UILabel *saveInfoLabel;
@end

@implementation NimbusGameDetailViewController

- (instancetype)initWithGame:(NimbusGame *)game {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _game = game;
        _config = [[NimbusGameLibrary shared] configFor:game.path];
    }
    return self;
}

- (UILabel *)makeLabel:(NSString *)text color:(UIColor *)color size:(CGFloat)size {
    UILabel *l = [[UILabel alloc] init];
    l.text = text;
    l.textColor = color;
    l.font = [UIFont systemFontOfSize:size];
    l.numberOfLines = 0;
    return l;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.07 green:0.08 blue:0.12 alpha:1.0];
    self.title = self.game.name;
    self.navigationItem.leftBarButtonItem =
        [[UIBarButtonItem alloc] initWithTitle:@"关闭" style:UIBarButtonItemStylePlain target:self action:@selector(closeTapped)];

    UIScrollView *scroll = [[UIScrollView alloc] init];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:scroll];
    UIStackView *stack = [[UIStackView alloc] init];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 10.0;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [scroll addSubview:stack];

    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
        [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:16.0],
        [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-24.0],
        [stack.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor constant:16.0],
        [stack.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor constant:-16.0],
    ]];

    CGFloat gray = 0.62;
    [stack addArrangedSubview:[self makeLabel:self.game.path color:[UIColor colorWithWhite:gray alpha:1.0] size:11.0]];

    [stack addArrangedSubview:[self makeLabel:@"内核（自动识别）" color:[UIColor colorWithWhite:gray alpha:1.0] size:12.0]];
    self.engineControl = [[UISegmentedControl alloc] initWithItems:@[@"自动", @"XP3", @"PFS", @"ONS"]];
    self.engineControl.selectedSegmentIndex = 0;
    NSString *engine = [NimbusGameLibrary normalizeEngine:self.config[@"engine"]];
    if ([engine isEqualToString:@"krkr"]) self.engineControl.selectedSegmentIndex = 1;
    else if ([engine isEqualToString:@"artemis"]) self.engineControl.selectedSegmentIndex = 2;
    else if ([engine isEqualToString:@"onscripter"]) self.engineControl.selectedSegmentIndex = 3;
    [self.engineControl addTarget:self action:@selector(engineChanged) forControlEvents:UIControlEventValueChanged];
    [stack addArrangedSubview:self.engineControl];

    self.optionsStack = [[UIStackView alloc] init];
    self.optionsStack.axis = UILayoutConstraintAxisVertical;
    self.optionsStack.spacing = 8.0;
    [stack addArrangedSubview:self.optionsStack];

    [stack addArrangedSubview:[self makeLabel:@"启动文件" color:[UIColor colorWithWhite:gray alpha:1.0] size:12.0]];
    self.startupField = [[UITextField alloc] init];
    self.startupField.text = self.config[@"startup"];
    self.startupField.placeholder = [NimbusGameLibrary defaultStartup:[self resolvedEngine]];
    self.startupField.textColor = [UIColor whiteColor];
    self.startupField.backgroundColor = [UIColor colorWithWhite:0.12 alpha:1.0];
    self.startupField.layer.cornerRadius = 8.0;
    [[self.startupField.heightAnchor constraintEqualToConstant:38.0] setActive:YES];
    [stack addArrangedSubview:self.startupField];

    [stack addArrangedSubview:[self makeLabel:@"额外启动参数" color:[UIColor colorWithWhite:gray alpha:1.0] size:12.0]];
    self.argsField = [self styledField:self.config[@"args"] placeholder:@"可选"];
    [stack addArrangedSubview:self.argsField];

    [stack addArrangedSubview:[self makeLabel:@"标签（逗号分隔）" color:[UIColor colorWithWhite:gray alpha:1.0] size:12.0]];
    self.tagsField = [self styledField:self.config[@"tags"] placeholder:@"可选"];
    [stack addArrangedSubview:self.tagsField];

    UIStackView *isoRow = [[UIStackView alloc] init];
    isoRow.axis = UILayoutConstraintAxisHorizontal;
    isoRow.alignment = UIStackViewAlignmentCenter;
    isoRow.spacing = 10.0;
    UIStackView *isoText = [[UIStackView alloc] init];
    isoText.axis = UILayoutConstraintAxisVertical;
    [isoText addArrangedSubview:[self makeLabel:@"隔离存档" color:[UIColor whiteColor] size:14.0]];
    self.saveInfoLabel = [self makeLabel:@"" color:[UIColor colorWithWhite:gray alpha:1.0] size:10.0];
    self.saveInfoLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [isoText addArrangedSubview:self.saveInfoLabel];
    [isoRow addArrangedSubview:isoText];
    self.isolatedSwitch = [[UISwitch alloc] init];
    self.isolatedSwitch.on = [self.config[@"isolated"] boolValue];
    [isoRow addArrangedSubview:self.isolatedSwitch];
    [stack addArrangedSubview:isoRow];

    UIButton *saveBtn = [UIButton buttonWithType:UIButtonTypeSystem];
    [saveBtn setTitle:@"保存" forState:UIControlStateNormal];
    [saveBtn setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    saveBtn.backgroundColor = [UIColor colorWithWhite:0.22 alpha:1.0];
    saveBtn.layer.cornerRadius = 10.0;
    [[saveBtn.heightAnchor constraintEqualToConstant:44.0] setActive:YES];
    [saveBtn addTarget:self action:@selector(saveTapped) forControlEvents:UIControlEventTouchUpInside];
    [stack addArrangedSubview:saveBtn];

    UIButton *launchBtn = [UIButton buttonWithType:UIButtonTypeSystem];
    [launchBtn setTitle:@"启动游戏" forState:UIControlStateNormal];
    [launchBtn setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    launchBtn.backgroundColor = [UIColor colorWithRed:0.15 green:0.39 blue:0.92 alpha:1.0];
    launchBtn.layer.cornerRadius = 10.0;
    [[launchBtn.heightAnchor constraintEqualToConstant:44.0] setActive:YES];
    [launchBtn addTarget:self action:@selector(launchTapped) forControlEvents:UIControlEventTouchUpInside];
    [stack addArrangedSubview:launchBtn];

    [self rebuildOptions];
    [self updateSaveInfo];
}

- (UITextField *)styledField:(NSString *)text placeholder:(NSString *)placeholder {
    UITextField *f = [[UITextField alloc] init];
    f.text = text;
    f.placeholder = placeholder;
    f.textColor = [UIColor whiteColor];
    f.backgroundColor = [UIColor colorWithWhite:0.12 alpha:1.0];
    f.layer.cornerRadius = 8.0;
    f.leftView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 10, 38)];
    f.leftViewMode = UITextFieldViewModeAlways;
    [[f.heightAnchor constraintEqualToConstant:38.0] setActive:YES];
    return f;
}

- (NSString *)resolvedEngine {
    NSString *override = @"";
    switch (self.engineControl.selectedSegmentIndex) {
        case 1: override = @"krkr"; break;
        case 2: override = @"artemis"; break;
        case 3: override = @"onscripter"; break;
        default: override = @""; break;
    }
    return override.length > 0 ? override : self.game.autoEngine;
}

- (void)engineChanged {
    [self rebuildOptions];
    [self updateSaveInfo];
}

- (void)rebuildOptions {
    for (UIView *v in self.optionsStack.arrangedSubviews) {
        [self.optionsStack removeArrangedSubview:v];
        [v removeFromSuperview];
    }
    self.backendControl = nil;
    self.platformControl = nil;
    NSString *engine = [self resolvedEngine];
    UIColor *gray = [UIColor colorWithWhite:0.62 alpha:1.0];
    if ([engine isEqualToString:@"krkr"]) {
        [self.optionsStack addArrangedSubview:[self makeLabel:@"渲染后端" color:gray size:12.0]];
        NSArray *items = @[@"自动", @"软件", @"GL"];
        self.backendControl = [[UISegmentedControl alloc] initWithItems:items];
        NSString *b = self.config[@"backend"];
        self.backendControl.selectedSegmentIndex = 0;
        if ([b isEqualToString:@"software"]) self.backendControl.selectedSegmentIndex = 1;
        else if ([b isEqualToString:@"opengl"]) self.backendControl.selectedSegmentIndex = 2;
        [self.optionsStack addArrangedSubview:self.backendControl];
    } else if ([engine isEqualToString:@"artemis"]) {
        [self.optionsStack addArrangedSubview:[self makeLabel:@"平台（system.ini 段）" color:gray size:12.0]];
        self.platformControl = [[UISegmentedControl alloc] initWithItems:@[@"android", @"windows"]];
        NSString *p = self.config[@"platform"];
        self.platformControl.selectedSegmentIndex = [p isEqualToString:@"windows"] ? 1 : 0;
        [self.optionsStack addArrangedSubview:self.platformControl];
    }
}

- (void)updateSaveInfo {
    NSString *engine = [self resolvedEngine];
    self.saveInfoLabel.text = [NSString stringWithFormat:@"Documents/saves/%@/<游戏名>-hash", engine];
}

- (void)collectConfig {
    NSString *engine = @"";
    switch (self.engineControl.selectedSegmentIndex) {
        case 1: engine = @"krkr"; break;
        case 2: engine = @"artemis"; break;
        case 3: engine = @"onscripter"; break;
        default: engine = @""; break;
    }
    self.config[@"engine"] = engine;
    self.config[@"startup"] = self.startupField.text ?: @"";
    self.config[@"args"] = self.argsField.text ?: @"";
    self.config[@"tags"] = self.tagsField.text ?: @"";
    self.config[@"isolated"] = @(self.isolatedSwitch.isOn);
    if (self.backendControl) {
        NSInteger idx = self.backendControl.selectedSegmentIndex;
        self.config[@"backend"] = idx == 1 ? @"software" : (idx == 2 ? @"opengl" : @"auto");
    }
    if (self.platformControl) {
        self.config[@"platform"] = self.platformControl.selectedSegmentIndex == 1 ? @"windows" : @"android";
    }
}

- (void)saveTapped {
    [self collectConfig];
    [[NimbusGameLibrary shared] saveConfig:self.config forPath:self.game.path];
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:nil message:@"已保存" preferredStyle:UIAlertControllerStyleAlert];
    [self presentViewController:alert animated:YES completion:^{
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.6 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            [alert dismissViewControllerAnimated:YES completion:nil];
        });
    }];
}

- (void)launchTapped {
    [self collectConfig];
    [[NimbusGameLibrary shared] saveConfig:self.config forPath:self.game.path];
    NimbusGame *game = self.game;
    void (^cb)(NimbusGame *) = self.onLaunch;
    UIViewController *presenter = self.navigationController ? (UIViewController *)self.navigationController : self;
    [presenter dismissViewControllerAnimated:YES completion:^{
        if (cb) cb(game);
    }];
}

- (void)closeTapped {
    UIViewController *presenter = self.navigationController ? (UIViewController *)self.navigationController : self;
    [presenter dismissViewControllerAnimated:YES completion:nil];
}

@end
