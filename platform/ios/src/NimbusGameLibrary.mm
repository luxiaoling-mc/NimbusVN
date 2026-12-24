#import "NimbusGameLibrary.h"

#import <UIKit/UIKit.h>

static NSString *const kRootsKey = @"NimbusVN.roots";
static NSString *const kBookmarksKey = @"NimbusVN.rootBookmarks";
static NSString *const kScanDepthKey = @"NimbusVN.scanDepth";
static NSString *const kDefaultIsolatedKey = @"NimbusVN.defaultIsolated";
static NSString *const kConfigsKey = @"NimbusVN.configs";
static NSString *const kHistoryKey = @"NimbusVN.history";

@implementation NimbusGame
@end

@implementation NimbusHistoryItem
@end

@implementation NimbusLaunchPlan
@end

static NSString *NimbusFnvHash(NSString *path) {
    uint32_t h = 0x811c9dc5u;
    const char *utf8 = path.UTF8String;
    while (utf8 && *utf8) {
        h ^= (uint8_t)(*utf8++);
        h *= 0x01000193u;
    }
    return [NSString stringWithFormat:@"%08x", h];
}

@interface NimbusGameLibrary ()
@property (nonatomic, strong) NSMutableArray<NSString *> *mutableRoots;
@property (nonatomic, strong) NSMutableDictionary<NSString *, NSString *> *bookmarks;
@property (nonatomic, strong) NSMutableDictionary<NSString *, NSDictionary *> *configs;
@property (nonatomic, strong) NSMutableArray<NSDictionary *> *historyStore;
@property (nonatomic, strong) NSMutableArray<NSURL *> *scopedURLs;
@end

@implementation NimbusGameLibrary

+ (instancetype)shared {
    static NimbusGameLibrary *instance;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        instance = [[NimbusGameLibrary alloc] init];
        [instance loadState];
    });
    return instance;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _mutableRoots = [NSMutableArray array];
        _bookmarks = [NSMutableDictionary dictionary];
        _configs = [NSMutableDictionary dictionary];
        _historyStore = [NSMutableArray array];
        _scopedURLs = [NSMutableArray array];
        _scanDepth = 2;
        _defaultIsolated = NO;
    }
    return self;
}

- (NSString *)version {
    NSString *v = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
    return v ? v : @"0.1.0";
}

- (void)createDefaultGamesDir {
    NSArray<NSURL *> *urls = [[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask];
    if (urls.count == 0) return;
    NSString *games = [urls.firstObject.path stringByAppendingPathComponent:@"Games"];
    [[NSFileManager defaultManager] createDirectoryAtPath:games withIntermediateDirectories:YES attributes:nil error:nil];
    if ([self.mutableRoots count] == 0) {
        [self.mutableRoots addObject:games];
    }
}

- (void)loadState {
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    NSArray *roots = [ud arrayForKey:kRootsKey];
    if (roots) {
        for (NSString *p in roots) {
            if ([p isKindOfClass:[NSString class]] && p.length > 0) [self.mutableRoots addObject:p];
        }
    }
    NSDictionary *bms = [ud dictionaryForKey:kBookmarksKey];
    if (bms) {
        for (NSString *key in bms) {
            id val = bms[key];
            if ([val isKindOfClass:[NSString class]]) self.bookmarks[key] = val;
        }
    }
    NSInteger depth = [ud integerForKey:kScanDepthKey];
    if (depth >= 1 && depth <= 6) self.scanDepth = depth;
    if ([ud objectForKey:kDefaultIsolatedKey] != nil)
        self.defaultIsolated = [ud boolForKey:kDefaultIsolatedKey];
    NSDictionary *cfgs = [ud dictionaryForKey:kConfigsKey];
    if (cfgs) {
        for (NSString *key in cfgs) {
            id val = cfgs[key];
            if ([val isKindOfClass:[NSDictionary class]]) self.configs[key] = val;
        }
    }
    NSArray *hist = [ud arrayForKey:kHistoryKey];
    if (hist) {
        for (id item in hist) {
            if ([item isKindOfClass:[NSDictionary class]])
                [self.historyStore addObject:[(NSDictionary *)item mutableCopy]];
        }
    }

    // Re-activate security-scoped access for roots added through the picker.
    for (NSString *path in self.mutableRoots) {
        NSString *b64 = self.bookmarks[path];
        if (!b64 || b64.length == 0) continue;
        NSData *data = [[NSData alloc] initWithBase64EncodedString:b64 options:0];
        if (!data) continue;
        BOOL stale = NO;
        NSURL *url = [NSURL URLByResolvingBookmarkData:data
                                               options:NSURLBookmarkResolutionWithoutUI
                                         relativeToURL:nil
                                   bookmarkDataIsStale:&stale
                                                 error:nil];
        if (url && [url startAccessingSecurityScopedResource]) {
            [self.scopedURLs addObject:url];
        }
    }
    [self createDefaultGamesDir];
}

- (void)saveState {
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [ud setObject:[self.mutableRoots copy] forKey:kRootsKey];
    [ud setObject:[self.bookmarks copy] forKey:kBookmarksKey];
    [ud setInteger:self.scanDepth forKey:kScanDepthKey];
    [ud setBool:self.defaultIsolated forKey:kDefaultIsolatedKey];
    [ud setObject:[self.configs copy] forKey:kConfigsKey];
    [ud setObject:[self.historyStore copy] forKey:kHistoryKey];
    [ud synchronize];
}

- (NSMutableArray<NSString *> *)gameRoots { return self.mutableRoots; }

- (NSString *)primaryRoot {
    return self.mutableRoots.count > 0 ? self.mutableRoots[0] : @"";
}

- (void)setPrimaryRoot:(NSString *)path {
    if (path.length == 0) return;
    [self.mutableRoots removeObject:path];
    [self.mutableRoots insertObject:path atIndex:0];
    [self saveState];
}

- (void)addRootURL:(NSURL *)url {
    if (!url) return;
    NSString *path = url.path;
    if (path.length == 0) return;
    if (![self.mutableRoots containsObject:path]) {
        // Picked folders are copied out of the sandbox: keep access alive + persist bookmark.
        if ([url startAccessingSecurityScopedResource]) {
            [self.scopedURLs addObject:url];
            NSData *bm = [url bookmarkDataWithOptions:0
                        includingResourceValuesForKeys:nil
                                         relativeToURL:nil
                                                 error:nil];
            if (bm) {
                self.bookmarks[path] = [bm base64EncodedStringWithOptions:0];
            }
        }
        [self.mutableRoots addObject:path];
    }
    [self saveState];
}

- (BOOL)isDir:(NSString *)path {
    BOOL isDir = NO;
    if ([[NSFileManager defaultManager] fileExistsAtPath:path isDirectory:&isDir]) return isDir;
    return NO;
}

- (BOOL)isFile:(NSString *)path {
    BOOL isDir = NO;
    if ([[NSFileManager defaultManager] fileExistsAtPath:path isDirectory:&isDir]) return !isDir;
    return NO;
}

+ (NSString *)normalizeEngine:(NSString *)engineId {
    if (![engineId isKindOfClass:[NSString class]]) return @"";
    NSString *v = [[engineId stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] lowercaseString];
    if ([v isEqualToString:@"krkr"] ||
        [v isEqualToString:@"xp3"] || [v isEqualToString:@"tjs"]) return @"krkr";
    if ([v isEqualToString:@"artemis"] ||
        [v isEqualToString:@"pfs"]) return @"artemis";
    if ([v isEqualToString:@"ons"] || [v isEqualToString:@"onscripter"] ||
        [v isEqualToString:@"nscripter"] || [v isEqualToString:@"nscript"]) return @"onscripter";
    return @"";
}

+ (NSString *)engineLabel:(NSString *)engine {
    if ([engine isEqualToString:@"artemis"]) return @"PFS";
    if ([engine isEqualToString:@"onscripter"]) return @"ONS";
    return @"XP3";
}

+ (NSString *)engineName:(NSString *)engine {
    if ([engine isEqualToString:@"artemis"]) return @"artemis";
    if ([engine isEqualToString:@"onscripter"]) return @"onscripter";
    return @"krkr";
}

+ (NSString *)defaultStartup:(NSString *)engine {
    if ([engine isEqualToString:@"artemis"]) return @"root.pfs";
    if ([engine isEqualToString:@"onscripter"]) return @"nscript.dat";
    return @"data.xp3";
}

+ (NSString *)safeName:(NSString *)name {
    if (name.length == 0) return @"game";
    NSCharacterSet *bad = [NSCharacterSet characterSetWithCharactersInString:@"\\/:*?\"<>|"];
    NSMutableString *out = [NSMutableString string];
    NSString *trimmed = [name stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    for (NSUInteger i = 0; i < trimmed.length; i++) {
        unichar c = [trimmed characterAtIndex:i];
        if ([bad characterIsMember:c] || c == ' ' || c == '\t' || c == '\n') {
            [out appendString:@"_"];
        } else {
            [out appendFormat:@"%C", c];
        }
    }
    return out.length > 0 ? out : @"game";
}

+ (NSString *)fnvHash:(NSString *)path {
    return NimbusFnvHash(path);
}

- (NSString *)detectEngineAuto:(NSString *)path {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *names = [fm contentsOfDirectoryAtPath:path error:nil];
    if (!names) return @"";
    BOOL xp3 = NO, pfs = NO, ons = NO;
    for (NSString *name in names) {
        NSString *lower = [name lowercaseString];
        if ([lower hasSuffix:@".xp3"] || [lower isEqualToString:@"startup.tjs"]) xp3 = YES;
        else if ([lower hasSuffix:@".pfs"] || [lower isEqualToString:@"system.ini"]) pfs = YES;
        else if ([lower isEqualToString:@"nscript.dat"] || [lower isEqualToString:@"nscript.___"] ||
                 [lower hasSuffix:@".nsa"] || [lower hasSuffix:@".sar"]) ons = YES;
    }
    if (xp3) return @"krkr";
    if (pfs) return @"artemis";
    if (ons) return @"onscripter";
    return @"";
}

- (void)scanNode:(NSString *)dir
           depth:(NSInteger)depth
             out:(NSMutableArray<NimbusGame *> *)out
         visited:(NSInteger *)visited {
    if (*visited >= 2000) return;
    (*visited)++;
    NSString *engine = [self detectEngineAuto:dir];
    if (engine.length > 0) {
        NimbusGame *g = [[NimbusGame alloc] init];
        g.path = dir;
        g.name = dir.lastPathComponent;
        g.autoEngine = engine;
        [out addObject:g];
        return;
    }
    if (depth <= 1) return;
    NSArray *names = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:nil];
    NSArray *sorted = [names sortedArrayUsingSelector:@selector(localizedCaseInsensitiveCompare:)];
    for (NSString *name in sorted) {
        if (*visited >= 2000) break;
        NSString *child = [dir stringByAppendingPathComponent:name];
        if ([self isDir:child]) {
            [self scanNode:child depth:depth - 1 out:out visited:visited];
        }
    }
}

- (NSArray<NimbusGame *> *)scanGames {
    NSMutableArray<NimbusGame *> *out = [NSMutableArray array];
    NSInteger visited = 0;
    for (NSString *root in self.mutableRoots) {
        if (root.length == 0 || ![self isDir:root]) continue;
        [self scanNode:root depth:MAX(1, MIN(6, self.scanDepth)) out:out visited:&visited];
    }
    return out;
}

- (NSMutableDictionary *)configFor:(NSString *)path {
    NSDictionary *stored = self.configs[path];
    NSMutableDictionary *cfg = [NSMutableDictionary dictionary];
    cfg[@"engine"] = @"";
    cfg[@"startup"] = @"";
    cfg[@"args"] = @"";
    cfg[@"backend"] = @"auto";
    cfg[@"platform"] = @"android";
    cfg[@"isolated"] = @(self.defaultIsolated);
    cfg[@"tags"] = @"";
    if (stored) {
        for (NSString *key in stored) cfg[key] = stored[key];
    }
    return cfg;
}

- (void)saveConfig:(NSDictionary *)config forPath:(NSString *)path {
    if (path.length == 0) return;
    self.configs[path] = [config copy];
    [self saveState];
}

- (NSString *)resolvedEngineFor:(NimbusGame *)game {
    NSDictionary *cfg = self.configs[game.path];
    NSString *override = cfg ? [NimbusGameLibrary normalizeEngine:cfg[@"engine"]] : @"";
    return override.length > 0 ? override : game.autoEngine;
}

- (NSArray<NimbusHistoryItem *> *)history {
    NSMutableArray<NimbusHistoryItem *> *out = [NSMutableArray array];
    for (NSDictionary *dict in self.historyStore) {
        NimbusHistoryItem *item = [[NimbusHistoryItem alloc] init];
        item.path = dict[@"path"] ?: @"";
        item.name = dict[@"name"] ?: @"";
        item.engine = dict[@"engine"] ?: @"krkr";
        item.lastPlayed = [dict[@"lastPlayed"] doubleValue];
        item.playCount = [dict[@"playCount"] integerValue];
        [out addObject:item];
    }
    return out;
}

- (void)recordHistory:(NimbusGame *)game engine:(NSString *)engine {
    double now = [[NSDate date] timeIntervalSince1970];
    for (NSMutableDictionary *dict in self.historyStore) {
        if ([dict[@"path"] isEqualToString:game.path] && [dict[@"engine"] isEqualToString:engine]) {
            dict[@"lastPlayed"] = @(now);
            dict[@"playCount"] = @([dict[@"playCount"] integerValue] + 1);
            dict[@"name"] = game.name;
            [self saveState];
            return;
        }
    }
    NSMutableDictionary *entry = [NSMutableDictionary dictionary];
    entry[@"path"] = game.path ?: @"";
    entry[@"name"] = game.name ?: @"";
    entry[@"engine"] = engine ?: @"krkr";
    entry[@"lastPlayed"] = @(now);
    entry[@"playCount"] = @1;
    [self.historyStore insertObject:entry atIndex:0];
    if (self.historyStore.count > 50) [self.historyStore removeLastObject];
    [self saveState];
}

- (NSString *)saveDirForEngine:(NSString *)engine gamePath:(NSString *)gamePath {
    NSArray<NSURL *> *urls = [[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask];
    NSString *docs = urls.count > 0 ? urls.firstObject.path : NSTemporaryDirectory();
    NSString *base = [docs stringByAppendingPathComponent:@"saves"];
    NSString *dir = [[base stringByAppendingPathComponent:engine]
        stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%@",
            [NimbusGameLibrary safeName:gamePath.lastPathComponent],
            NimbusFnvHash(gamePath)]];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    return dir;
}

- (NSString *)findStartupInDir:(NSString *)dir configured:(NSString *)configured suffix:(NSString *)suffix fallback:(NSString *)fallback {
    if (configured.length > 0) {
        NSString *p = [dir stringByAppendingPathComponent:configured];
        if ([self isFile:p]) return configured;
    }
    NSString *pref = [dir stringByAppendingPathComponent:fallback];
    if ([self isFile:pref]) return fallback;
    NSArray *names = [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:nil]
        sortedArrayUsingSelector:@selector(localizedCaseInsensitiveCompare:)];
    for (NSString *name in names) {
        if ([[name lowercaseString] hasSuffix:suffix]) return name;
    }
    return fallback;
}

- (NimbusLaunchPlan *)launchPlanFor:(NimbusGame *)game {
    NSDictionary *cfg = [self configFor:game.path];
    NSString *engine = [NimbusGameLibrary normalizeEngine:cfg[@"engine"]];
    if (engine.length == 0) engine = game.autoEngine;

    NimbusLaunchPlan *plan = [[NimbusLaunchPlan alloc] init];
    plan.engine = engine;
    plan.saveDir = [self saveDirForEngine:engine gamePath:game.path];
    NSMutableArray<NSString *> *args = [NSMutableArray array];
    NSString *startup = [cfg[@"startup"] isKindOfClass:[NSString class]] ? cfg[@"startup"] : @"";
    NSString *configuredArgs = [cfg[@"args"] isKindOfClass:[NSString class]] ? cfg[@"args"] : @"";

    if ([engine isEqualToString:@"krkr"]) {
        NSString *file = [self findStartupInDir:game.path configured:startup suffix:@".xp3" fallback:@"data.xp3"];
        plan.gamePath = [game.path stringByAppendingPathComponent:file];
        NSString *backend = [cfg[@"backend"] isKindOfClass:[NSString class]] ? cfg[@"backend"] : @"auto";
        if ([backend isEqualToString:@"software"]) [args addObject:@"-render=software"];
        else if ([backend isEqualToString:@"opengl"]) [args addObject:@"-render=opengl"];
    } else if ([engine isEqualToString:@"artemis"]) {
        NSString *file = [self findStartupInDir:game.path configured:startup suffix:@".pfs" fallback:@"root.pfs"];
        NSString *pfs = [game.path stringByAppendingPathComponent:file];
        plan.gamePath = [self isFile:pfs] ? pfs : game.path;
        NSString *platform = [cfg[@"platform"] isKindOfClass:[NSString class]] ? cfg[@"platform"] : @"android";
        if (platform.length == 0) platform = @"android";
        [args addObject:[NSString stringWithFormat:@"--platform=%@", platform]];
    } else {
        plan.gamePath = game.path;
    }
    if (configuredArgs.length > 0) [args addObject:configuredArgs];
    plan.args = [args componentsJoinedByString:@" "];
    return plan;
}

@end
