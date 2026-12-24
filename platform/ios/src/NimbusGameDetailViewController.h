#pragma once
#import <UIKit/UIKit.h>
@class NimbusGame;

@interface NimbusGameDetailViewController : UIViewController
@property (nonatomic, copy) void (^onLaunch)(NimbusGame *game);
- (instancetype)initWithGame:(NimbusGame *)game;
@end
