#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, K93KeyboardBarPreset) {
    K93KeyboardBarPresetTerminal = 0,
    K93KeyboardBarPresetCode     = 1,
    K93KeyboardBarPresetPrompt   = 2,
    K93KeyboardBarPresetCustom   = 3
};

typedef NS_ENUM(NSInteger, K93SpecialKey) {
    K93SpecialKeyNone            = 0,
    K93SpecialKeyEscape          = 1,
    K93SpecialKeyTab             = 2,
    K93SpecialKeyControl         = 3,
    K93SpecialKeyAlt             = 4,
    K93SpecialKeyUp              = 5,
    K93SpecialKeyDown            = 6,
    K93SpecialKeyLeft            = 7,
    K93SpecialKeyRight           = 8,
    K93SpecialKeyHome            = 9,
    K93SpecialKeyEnd             = 10,
    K93SpecialKeyPageUp          = 11,
    K93SpecialKeyPageDown        = 12,
    K93SpecialKeyEnter           = 13,
    K93SpecialKeyBackspace       = 14,
    K93SpecialKeyDelete          = 15,
    K93SpecialKeyDismissKeyboard = 16
};

typedef NS_OPTIONS(NSUInteger, K93KeyModifierFlags) {
    K93KeyModifierNone    = 0,
    K93KeyModifierControl = 1u << 0,
    K93KeyModifierAlt     = 1u << 1,
    K93KeyModifierShift   = 1u << 2,
    K93KeyModifierCommand = 1u << 3
};

@interface K93AccessoryKeyItem : NSObject

@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy, nullable) NSString *insertText;
@property (nonatomic, assign) K93SpecialKey specialKey;
@property (nonatomic, assign) BOOL isModifier;
@property (nonatomic, assign) CGFloat width; /* 0 = automatic based on title */

+ (instancetype)keyWithTitle:(NSString *)title insertText:(NSString *)insertText;
+ (instancetype)keyWithTitle:(NSString *)title specialKey:(K93SpecialKey)specialKey;
+ (instancetype)modifierKeyWithTitle:(NSString *)title specialKey:(K93SpecialKey)specialKey;

@end

@class K93KeyboardAccessoryBar;

@protocol K93KeyboardAccessoryBarDelegate <NSObject>
@optional
- (void)keyboardAccessoryBar:(K93KeyboardAccessoryBar *)bar
                  didTapText:(NSString *)text
                   modifiers:(K93KeyModifierFlags)modifiers;
- (void)keyboardAccessoryBar:(K93KeyboardAccessoryBar *)bar
            didTapSpecialKey:(K93SpecialKey)specialKey
                   modifiers:(K93KeyModifierFlags)modifiers;
- (void)keyboardAccessoryBar:(K93KeyboardAccessoryBar *)bar
          didChangeModifiers:(K93KeyModifierFlags)modifiers;
@end

/*
 * K93KeyboardAccessoryBar
 * Programmable 44 px specular glass inputAccessoryView bar with sticky CTRL/ALT
 * modifiers and presets for Terminal, Code, AI/Prompt, and Custom key arrays.
 */
@interface K93KeyboardAccessoryBar : UIView

@property (nonatomic, weak, nullable) id<K93KeyboardAccessoryBarDelegate> delegate;
@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, assign, readonly) K93KeyboardBarPreset preset;
@property (nonatomic, copy, readonly) NSArray<K93AccessoryKeyItem *> *items;
@property (nonatomic, assign, readonly) K93KeyModifierFlags activeModifiers;
@property (nonatomic, assign) BOOL stickyModifiers; /* default YES */

@property (nonatomic, copy, nullable) void (^onKeyText)(NSString *text, K93KeyModifierFlags modifiers);
@property (nonatomic, copy, nullable) void (^onSpecialKey)(K93SpecialKey key, K93KeyModifierFlags modifiers);
@property (nonatomic, copy, nullable) void (^onModifiersChanged)(K93KeyModifierFlags modifiers);

- (instancetype)initWithPreset:(K93KeyboardBarPreset)preset theme:(nullable K93Theme *)theme;
- (instancetype)initWithItems:(NSArray<K93AccessoryKeyItem *> *)items theme:(nullable K93Theme *)theme;

- (void)setPreset:(K93KeyboardBarPreset)preset;
- (void)setItems:(NSArray<K93AccessoryKeyItem *> *)items;
- (void)clearModifiers;
- (K93KeyModifierFlags)consumeActiveModifiers;
- (void)applyTheme:(K93Theme *)theme;

+ (NSArray<K93AccessoryKeyItem *> *)itemsForPreset:(K93KeyboardBarPreset)preset;

@end

/*
 * K93HardwareKeyRouter
 * iOS 8 UIKeyCommand mapper for Bluetooth 2.1 external hardware keyboards.
 */
@interface K93HardwareKeyRouter : NSObject

- (void)bindInput:(NSString *)input
    modifierFlags:(UIKeyModifierFlags)modifierFlags
          handler:(void (^)(void))handler;

- (void)bindCtrlLetter:(NSString *)letter
               handler:(void (^)(void))handler;

- (void)bindArrowKeysWithHandler:(void (^)(K93SpecialKey arrowKey, UIKeyModifierFlags flags))handler;

- (void)removeAllBindings;

- (NSArray<UIKeyCommand *> *)keyCommandsForAction:(SEL)action;
- (BOOL)handleKeyCommand:(UIKeyCommand *)command;

@end

NS_ASSUME_NONNULL_END
