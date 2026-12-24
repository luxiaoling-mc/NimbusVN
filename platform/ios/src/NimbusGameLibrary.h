#pragma once
#import <Foundation/Foundation.h>

@interface NimbusGame : NSObject
@property (nonatomic, copy) NSString *path;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, copy) NSString *autoEngine; // krkr / artemis / onscripter
@end

@interface NimbusHistoryItem : NSObject
@property (nonatomic, copy) NSString *path;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, copy) NSString *engine;
@property (nonatomic, assign) double lastPlayed;
@property (nonatomic, assign) NSInteger playCount;
@end

@interface NimbusLaunchPlan : NSObject
@property (nonatomic, copy) NSString *engine;
@property (nonatomic, copy) NSString *gamePath;
@property (nonatomic, copy) NSString *saveDir;
@property (nonatomic, copy) NSString *args;
@end

@interface NimbusGameLibrary : NSObject

+ (instancetype)shared;

@property (nonatomic, strong, readonly) NSMutableArray<NSString *> *gameRoots;
@property (nonatomic, assign) NSInteger scanDepth;
@property (nonatomic, assign) BOOL defaultIsolated;
@property (nonatomic, copy, readonly) NSString *version;

- (void)loadState;
- (void)saveState;

- (NSString *)primaryRoot;
- (void)setPrimaryRoot:(NSString *)path;
- (void)addRootURL:(NSURL *)url;

- (NSArray<NimbusGame *> *)scanGames;
- (NSString *)resolvedEngineFor:(NimbusGame *)game;
- (BOOL)isDir:(NSString *)path;
- (BOOL)isFile:(NSString *)path;

- (NSMutableDictionary *)configFor:(NSString *)path;
- (void)saveConfig:(NSDictionary *)config forPath:(NSString *)path;

- (NSArray<NimbusHistoryItem *> *)history;
- (void)recordHistory:(NimbusGame *)game engine:(NSString *)engine;

- (NimbusLaunchPlan *)launchPlanFor:(NimbusGame *)game;

+ (NSString *)engineLabel:(NSString *)engine;
+ (NSString *)engineName:(NSString *)engine;
+ (NSString *)defaultStartup:(NSString *)engine;
+ (NSString *)normalizeEngine:(NSString *)engineId;
+ (NSString *)safeName:(NSString *)name;

@end
