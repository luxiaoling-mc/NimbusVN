#import "NimbusLauncherViewController.h"
#import <QuartzCore/QuartzCore.h>

#import "NimbusGameLibrary.h"
#import "NimbusGameDetailViewController.h"
#import "NimbusGameViewController.h"

@interface NimbusTapView : UIControl
@property (nonatomic, copy) void (^onTap)(void);
@end

@implementation NimbusTapView
- (instancetype)init {
    self = [super init];
    if (self) {
        self.backgroundColor = [UIColor colorWithWhite:0.11 alpha:1.0];
        self.layer.cornerRadius = 10.0;
        [self addTarget:self action:@selector(tapped) forControlEvents:UIControlEventTouchUpInside];
    }
    return self;
}
- (void)tapped {
    if (self.onTap) self.onTap();
}
@end

@interface NimbusGameCard : NimbusTapView
@property (nonatomic, strong) NimbusGame *game;
@property (nonatomic, copy) void (^onPlay)(NimbusGame *);
- (instancetype)initWithGame:(NimbusGame *)game badge:(NSString *)badge;
@end

@implementation NimbusGameCard
- (instancetype)initWithGame:(NimbusGame *)game badge:(NSString *)badge {
    self = [super init];
    if (self) {
        _game = game;
        UILabel *name = [[UILabel alloc] init];
        name.text = game.name;
        name.textColor = [UIColor whiteColor];
        name.font = [UIFont systemFontOfSize:16.0 weight:UIFontWeightMedium];
        name.lineBreakMode = NSLineBreakByTruncatingTail;
        UILabel *path = [[UILabel alloc] init];
        path.text = game.path;
        path.textColor = [UIColor colorWithWhite:0.55 alpha:1.0];
        path.font = [UIFont systemFontOfSize:11.0];
        path.lineBreakMode = NSLineBreakByTruncatingMiddle;
        UIStackView *text = [[UIStackView alloc] initWithArrangedSubviews:@[name, path]];
        text.axis = UILayoutConstraintAxisVertical;
        text.spacing = 3.0;
        text.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:text];

        UILabel *badgeLabel = [[UILabel alloc] init];
        badgeLabel.text = badge;
        badgeLabel.textColor = [UIColor colorWithRed:0.58 green:0.77 blue:0.99 alpha:1.0];
        badgeLabel.font = [UIFont systemFontOfSize:11.0 weight:UIFontWeightMedium];
        badgeLabel.backgroundColor = [UIColor colorWithRed:0.12 green:0.16 blue:0.23 alpha:1.0];
        badgeLabel.layer.cornerRadius = 5.0;
        badgeLabel.clipsToBounds = YES;
        badgeLabel.textAlignment = NSTextAlignmentCenter;
        badgeLabel.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:badgeLabel];

        UIButton *play = [UIButton buttonWithType:UIButtonTypeSystem];
        [play setTitle:@"启动" forState:UIControlStateNormal];
        [play setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
        play.titleLabel.font = [UIFont systemFontOfSize:13.0 weight:UIFontWeightMedium];
        play.backgroundColor = [UIColor colorWithRed:0.15 green:0.39 blue:0.92 alpha:1.0];
        play.layer.cornerRadius = 8.0;
        play.contentEdgeInsets = UIEdgeInsetsMake(0, 12, 0, 12);
        play.translatesAutoresizingMaskIntoConstraints = NO;
        [play addTarget:self action:@selector(playTapped) forControlEvents:UIControlEventTouchUpInside];
        [self addSubview:play];

        [NSLayoutConstraint activateConstraints:@[
            [self.heightAnchor constraintEqualToConstant:64.0],
            [text.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:12.0],
            [text.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [play.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-12.0],
            [play.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [play.heightAnchor constraintEqualToConstant:32.0],
            [badgeLabel.trailingAnchor constraintEqualToAnchor:play.leadingAnchor constant:-8.0],
            [badgeLabel.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [badgeLabel.widthAnchor constraintGreaterThanOrEqualToConstant:42.0],
            [text.trailingAnchor constraintLessThanOrEqualToAnchor:badgeLabel.leadingAnchor constant:-8.0],
        ]];
    }
    return self;
}
- (void)playTapped {
    if (self.onPlay) self.onPlay(self.game);
}
@end

@interface NimbusLauncherViewController () <UIDocumentPickerDelegate, UITextFieldDelegate>
@property (nonatomic, strong) NimbusGameLibrary *library;
@property (nonatomic, strong) NSArray<NimbusGame *> *allGames;
@property (nonatomic, strong) NSArray<NimbusHistoryItem *> *history;
@property (nonatomic, strong) NSArray<NimbusGame *> *visibleGames;
@property (nonatomic, strong) UISegmentedControl *tabs;
@property (nonatomic, strong) UIView *content;
@property (nonatomic, strong) UITextField *searchField;
@property (nonatomic, strong) UIStackView *listStack;
@property (nonatomic, copy) NSString *searchText;
@end

@implementation NimbusLauncherViewController

- (instancetype)init {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _library = [NimbusGameLibrary shared];
        _allGames = @[];
        _history = @[];
        _visibleGames = @[];
        _searchText = @"";
    }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.07 green:0.08 blue:0.12 alpha:1.0];
    self.title = [NSString stringWithFormat:@"NimbusVN v%@", self.library.version];
    self.navigationController.navigationBar.barStyle = UIBarStyleBlack;
    self.navigationItem.rightBarButtonItem =
        [[UIBarButtonItem alloc] initWithTitle:@"刷新" style:UIBarButtonItemStylePlain target:self action:@selector(refreshData)];

    self.tabs = [[UISegmentedControl alloc] initWithItems:@[@"游戏库", @"历史", @"设置"]];
    self.tabs.selectedSegmentIndex = 0;
    self.tabs.translatesAutoresizingMaskIntoConstraints = NO;
    [self.tabs addTarget:self action:@selector(tabChanged) forControlEvents:UIControlEventValueChanged];
    [self.view addSubview:self.tabs];

    self.content = [[UIView alloc] init];
    self.content.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:self.content];

    [NSLayoutConstraint activateConstraints:@[
        [self.tabs.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:8.0],
        [self.tabs.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:12.0],
        [self.tabs.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-12.0],
        [self.content.topAnchor constraintEqualToAnchor:self.tabs.bottomAnchor constant:8.0],
        [self.content.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [self.content.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
        [self.content.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
    ]];
    [self refreshData];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self refreshData];
}

- (void)refreshData {
    self.allGames = [self.library scanGames];
    self.history = [self.library history];
    [self applyFilter];
    [self rebuildContent];
}

- (void)applyFilter {
    if (self.searchText.length == 0) {
        self.visibleGames = self.allGames;
        return;
    }
    NSString *q = [self.searchText lowercaseString];
    NSMutableArray<NimbusGame *> *out = [NSMutableArray array];
    for (NimbusGame *g in self.allGames) {
        NSDictionary *cfg = [self.library configFor:g.path];
        NSString *tags = [cfg[@"tags"] isKindOfClass:[NSString class]] ? [cfg[@"tags"] lowercaseString] : @"";
        if ([[g.name lowercaseString] containsString:q] ||
            [[g.path lowercaseString] containsString:q] ||
            [tags containsString:q]) {
            [out addObject:g];
        }
    }
    self.visibleGames = out;
}

- (UILabel *)label:(NSString *)text color:(UIColor *)color size:(CGFloat)size {
    UILabel *l = [[UILabel alloc] init];
    l.text = text;
    l.textColor = color;
    l.font = [UIFont systemFontOfSize:size];
    l.numberOfLines = 0;
    return l;
}

- (UIButton *)button:(NSString *)title color:(UIColor *)color action:(SEL)action {
    UIButton *b = [UIButton buttonWithType:UIButtonTypeSystem];
    [b setTitle:title forState:UIControlStateNormal];
    [b setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    b.titleLabel.font = [UIFont systemFontOfSize:13.0];
    b.backgroundColor = color;
    b.layer.cornerRadius = 8.0;
    b.contentEdgeInsets = UIEdgeInsetsMake(0, 12, 0, 12);
    [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    return b;
}

- (void)clearContent {
    for (UIView *v in self.content.subviews) [v removeFromSuperview];
    self.searchField = nil;
    self.listStack = nil;
}

- (void)rebuildContent {
    [self clearContent];
    if (self.tabs.selectedSegmentIndex == 0) [self buildLibraryView];
    else if (self.tabs.selectedSegmentIndex == 1) [self buildHistoryView];
    else [self buildSettingsView];
}

- (void)buildLibraryView {
    UIStackView *root = [[UIStackView alloc] init];
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 8.0;
    root.translatesAutoresizingMaskIntoConstraints = NO;
    [self.content addSubview:root];
    [NSLayoutConstraint activateConstraints:@[
        [root.topAnchor constraintEqualToAnchor:self.content.topAnchor constant:4.0],
        [root.leadingAnchor constraintEqualToAnchor:self.content.leadingAnchor constant:12.0],
        [root.trailingAnchor constraintEqualToAnchor:self.content.trailingAnchor constant:-12.0],
        [root.bottomAnchor constraintEqualToAnchor:self.content.bottomAnchor],
    ]];

    UIScrollView *pathScroll = [[UIScrollView alloc] init];
    pathScroll.showsHorizontalScrollIndicator = YES;
    UILabel *rootLabel = [self label:[self.library primaryRoot].length > 0 ? [self.library primaryRoot] : @"未选择游戏目录"
                                color:[UIColor colorWithWhite:0.65 alpha:1.0]
                                 size:12.0];
    rootLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [pathScroll addSubview:rootLabel];
    [[pathScroll.heightAnchor constraintEqualToConstant:22.0] setActive:YES];
    [NSLayoutConstraint activateConstraints:@[
        [rootLabel.leadingAnchor constraintEqualToAnchor:pathScroll.contentLayoutGuide.leadingAnchor],
        [rootLabel.trailingAnchor constraintEqualToAnchor:pathScroll.contentLayoutGuide.trailingAnchor],
        [rootLabel.centerYAnchor constraintEqualToAnchor:pathScroll.centerYAnchor],
        [rootLabel.heightAnchor constraintEqualToAnchor:pathScroll.frameLayoutGuide.heightAnchor],
    ]];
    [root addArrangedSubview:pathScroll];

    UIStackView *buttons = [[UIStackView alloc] init];
    buttons.axis = UILayoutConstraintAxisHorizontal;
    buttons.spacing = 8.0;
    UIButton *pick = [self button:@"选择目录" color:[UIColor colorWithWhite:0.22 alpha:1.0] action:@selector(pickDirectory)];
    UIButton *scan = [self button:@"扫描" color:[UIColor colorWithRed:0.15 green:0.39 blue:0.92 alpha:1.0] action:@selector(scanTapped)];
    [buttons addArrangedSubview:pick];
    [buttons addArrangedSubview:scan];
    [[pick.heightAnchor constraintEqualToConstant:36.0] setActive:YES];
    [[scan.heightAnchor constraintEqualToConstant:36.0] setActive:YES];
    [root addArrangedSubview:buttons];

    self.searchField = [[UITextField alloc] init];
    self.searchField.text = self.searchText;
    self.searchField.placeholder = @"搜索游戏名 / 路径 / 标签";
    self.searchField.textColor = [UIColor whiteColor];
    self.searchField.backgroundColor = [UIColor colorWithWhite:0.12 alpha:1.0];
    self.searchField.layer.cornerRadius = 8.0;
    self.searchField.leftView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 10, 34)];
    self.searchField.leftViewMode = UITextFieldViewModeAlways;
    self.searchField.clearButtonMode = UITextFieldViewModeWhileEditing;
    [self.searchField addTarget:self action:@selector(searchChanged) forControlEvents:UIControlEventEditingChanged];
    [[self.searchField.heightAnchor constraintEqualToConstant:36.0] setActive:YES];
    [root addArrangedSubview:self.searchField];

    UIScrollView *scroll = [[UIScrollView alloc] init];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [root addArrangedSubview:scroll];
    self.listStack = [[UIStackView alloc] init];
    self.listStack.axis = UILayoutConstraintAxisVertical;
    self.listStack.spacing = 8.0;
    self.listStack.translatesAutoresizingMaskIntoConstraints = NO;
    [scroll addSubview:self.listStack];
    [NSLayoutConstraint activateConstraints:@[
        [self.listStack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor],
        [self.listStack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-12.0],
        [self.listStack.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor],
        [self.listStack.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor],
    ]];
    [[scroll.bottomAnchor constraintEqualToAnchor:root.bottomAnchor] setActive:YES];
    [self fillGameList];
}

- (void)fillGameList {
    if (!self.listStack) return;
    for (UIView *v in self.listStack.arrangedSubviews) {
        [self.listStack removeArrangedSubview:v];
        [v removeFromSuperview];
    }
    if (self.visibleGames.count == 0) {
        UILabel *empty = [self label:(self.allGames.count == 0 ? @"没有游戏\n选择游戏目录后点击「扫描」\n支持 XP3/TJS、PFS、ONS 游戏" : @"没有匹配的游戏")
                               color:[UIColor colorWithWhite:0.45 alpha:1.0]
                                size:14.0];
        empty.textAlignment = NSTextAlignmentCenter;
        empty.numberOfLines = 4;
        [self.listStack addArrangedSubview:empty];
        return;
    }
    __weak NimbusLauncherViewController *weakSelf = self;
    for (NimbusGame *game in self.visibleGames) {
        NSString *engine = [self.library resolvedEngineFor:game];
        NimbusGameCard *card = [[NimbusGameCard alloc] initWithGame:game badge:[NimbusGameLibrary engineLabel:engine]];
        __weak NimbusGameCard *weakCard = card;
        card.onTap = ^{
            [weakSelf openDetail:weakCard.game];
        };
        card.onPlay = ^(NimbusGame *g) {
            [weakSelf launchGame:g];
        };
        [self.listStack addArrangedSubview:card];
    }
}

- (void)searchChanged {
    self.searchText = self.searchField.text ?: @"";
    [self applyFilter];
    [self fillGameList];
}

- (void)tabChanged {
    [self rebuildContent];
}

- (void)scanTapped {
    [self refreshData];
}

- (void)pickDirectory {
    UIDocumentPickerViewController *picker = nil;
    if (@available(iOS 14.0, *)) {
        picker = [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[@"public.folder"]
                                                                         inMode:UIDocumentPickerModeOpen];
    } else {
        picker = [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[@"public.folder"]
                                                                         inMode:UIDocumentPickerModeOpen];
    }
    picker.allowsMultipleSelection = NO;
    picker.delegate = self;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    if (urls.count > 0) {
        [self.library addRootURL:urls.firstObject];
        [self refreshData];
    }
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller {
    (void)controller;
}

- (void)openDetail:(NimbusGame *)game {
    NimbusGameDetailViewController *detail = [[NimbusGameDetailViewController alloc] initWithGame:game];
    __weak NimbusLauncherViewController *weakSelf = self;
    detail.onLaunch = ^(NimbusGame *g) {
        [weakSelf launchGame:g];
    };
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:detail];
    nav.modalPresentationStyle = UIModalPresentationFormSheet;
    [self presentViewController:nav animated:YES completion:nil];
}

- (void)launchGame:(NimbusGame *)game {
    NimbusLaunchPlan *plan = [self.library launchPlanFor:game];
    [self.library recordHistory:game engine:plan.engine];
    NimbusGameViewController *gameVC = [[NimbusGameViewController alloc] initWithPlan:plan];
    [self presentViewController:gameVC animated:YES completion:nil];
}

- (void)buildHistoryView {
    UIScrollView *scroll = [[UIScrollView alloc] init];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [self.content addSubview:scroll];
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:self.content.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:self.content.bottomAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:self.content.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:self.content.trailingAnchor],
    ]];
    UIStackView *stack = [[UIStackView alloc] init];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 8.0;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [scroll addSubview:stack];
    [NSLayoutConstraint activateConstraints:@[
        [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:8.0],
        [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-12.0],
        [stack.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor constant:12.0],
        [stack.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor constant:-12.0],
    ]];
    if (self.history.count == 0) {
        UILabel *empty = [self label:@"暂无游戏历史记录" color:[UIColor colorWithWhite:0.45 alpha:1.0] size:14.0];
        empty.textAlignment = NSTextAlignmentCenter;
        [stack addArrangedSubview:empty];
        return;
    }
    NSDateFormatter *fmt = [[NSDateFormatter alloc] init];
    fmt.dateFormat = @"yyyy-MM-dd HH:mm";
    __weak NimbusLauncherViewController *weakSelf = self;
    for (NimbusHistoryItem *item in self.history) {
        NimbusTapView *card = [[NimbusTapView alloc] init];
        UILabel *name = [self label:item.name color:[UIColor whiteColor] size:15.0];
        NSDate *date = [NSDate dateWithTimeIntervalSince1970:item.lastPlayed];
        NSString *sub = [NSString stringWithFormat:@"%@ · 已玩 %ld 次",
                         [fmt stringFromDate:date], (long)item.playCount];
        UILabel *detail = [self label:sub color:[UIColor colorWithWhite:0.55 alpha:1.0] size:11.0];
        UILabel *badge = [self label:[NimbusGameLibrary engineLabel:item.engine]
                               color:[UIColor colorWithRed:0.58 green:0.77 blue:0.99 alpha:1.0]
                                size:11.0];
        badge.textAlignment = NSTextAlignmentRight;
        UIStackView *text = [[UIStackView alloc] initWithArrangedSubviews:@[name, detail]];
        text.axis = UILayoutConstraintAxisVertical;
        text.spacing = 3.0;
        text.translatesAutoresizingMaskIntoConstraints = NO;
        badge.translatesAutoresizingMaskIntoConstraints = NO;
        [card addSubview:text];
        [card addSubview:badge];
        [NSLayoutConstraint activateConstraints:@[
            [card.heightAnchor constraintEqualToConstant:60.0],
            [text.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:12.0],
            [text.centerYAnchor constraintEqualToAnchor:card.centerYAnchor],
            [badge.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-12.0],
            [badge.centerYAnchor constraintEqualToAnchor:card.centerYAnchor],
            [text.trailingAnchor constraintLessThanOrEqualToAnchor:badge.leadingAnchor constant:-8.0],
        ]];
        NimbusHistoryItem *hist = item;
        card.onTap = ^{
            NimbusGame *g = [[NimbusGame alloc] init];
            g.path = hist.path;
            g.name = hist.name;
            NSString *e = [NimbusGameLibrary normalizeEngine:hist.engine];
            g.autoEngine = e.length > 0 ? e : @"krkr";
            [weakSelf launchGame:g];
        };
        [stack addArrangedSubview:card];
    }
}

- (void)buildSettingsView {
    UIScrollView *scroll = [[UIScrollView alloc] init];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [self.content addSubview:scroll];
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:self.content.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:self.content.bottomAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:self.content.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:self.content.trailingAnchor],
    ]];
    UIStackView *stack = [[UIStackView alloc] init];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 10.0;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [scroll addSubview:stack];
    [NSLayoutConstraint activateConstraints:@[
        [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:10.0],
        [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-20.0],
        [stack.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor constant:16.0],
        [stack.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor constant:-16.0],
    ]];
    UIColor *gray = [UIColor colorWithWhite:0.62 alpha:1.0];
    [stack addArrangedSubview:[self label:@"目录扫描深度" color:gray size:13.0]];
    NSArray<NSString *> *depths = @[@"1", @"2", @"3", @"4", @"5", @"6"];
    UISegmentedControl *depthCtl = [[UISegmentedControl alloc] initWithItems:depths];
    depthCtl.selectedSegmentIndex = MAX(0, MIN(5, self.library.scanDepth - 1));
    [depthCtl addTarget:self action:@selector(depthChanged:) forControlEvents:UIControlEventValueChanged];
    [stack addArrangedSubview:depthCtl];

    UIStackView *isoRow = [[UIStackView alloc] init];
    isoRow.axis = UILayoutConstraintAxisHorizontal;
    isoRow.alignment = UIStackViewAlignmentCenter;
    UIStackView *isoText = [[UIStackView alloc] init];
    isoText.axis = UILayoutConstraintAxisVertical;
    [isoText addArrangedSubview:[self label:@"默认隔离存档" color:[UIColor whiteColor] size:14.0]];
    [isoText addArrangedSubview:[self label:@"每个游戏使用应用私有目录，不写游戏目录" color:gray size:11.0]];
    [isoRow addArrangedSubview:isoText];
    UISwitch *isoSwitch = [[UISwitch alloc] init];
    isoSwitch.on = self.library.defaultIsolated;
    [isoSwitch addTarget:self action:@selector(isolatedChanged:) forControlEvents:UIControlEventValueChanged];
    [isoRow addArrangedSubview:isoSwitch];
    [stack addArrangedSubview:isoRow];

    [stack addArrangedSubview:[self label:@"内核识别规则" color:gray size:13.0]];
    [stack addArrangedSubview:[self label:@"data.xp3 / *.xp3 / startup.tjs → krkr (XP3)\nroot.pfs / *.pfs / system.ini → artemis (PFS)\nnscript.dat / *.nsa / *.sar → onscripter (ONS)"
                                          color:[UIColor colorWithWhite:0.78 alpha:1.0]
                                           size:12.0]];
    [stack addArrangedSubview:[self label:@"游戏文件可通过「文件」App 放入 我的 iPhone/NimbusVN/Games，或使用「选择目录」添加外部文件夹。"
                                          color:[UIColor colorWithWhite:0.78 alpha:1.0]
                                           size:12.0]];
    [stack addArrangedSubview:[self label:@"操作手势\n单指轻点 = 左键\n双指轻点 = 右键（菜单）\n双指上下滑 = 滚轮（回想/翻页）\n三指轻点 = 右键\n长按拖动 = 按住左键拖动"
                                          color:[UIColor colorWithWhite:0.78 alpha:1.0]
                                           size:12.0]];
}

- (void)depthChanged:(UISegmentedControl *)sender {
    self.library.scanDepth = sender.selectedSegmentIndex + 1;
    [self.library saveState];
    [self refreshData];
}

- (void)isolatedChanged:(UISwitch *)sender {
    self.library.defaultIsolated = sender.isOn;
    [self.library saveState];
}

@end
