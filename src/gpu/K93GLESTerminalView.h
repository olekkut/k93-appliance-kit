/*
 * K93GLESTerminalView.h
 * K93ApplianceKit - 60-FPS OpenGL ES 2.0 Terminal View backed by K93TerminalCore.
 * Pre-rasterizes ASCII + box-drawing/common Unicode glyphs via CoreText into a
 * single 512x512 GL_ALPHA atlas (256 KB VRAM) and draws the entire grid in 2
 * batched draw calls (pass 1: background quads, pass 2: tinted glyph quads).
 */

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import "gpu/K93GLESContext.h"
#import "gpu/K93TerminalCore.h"

@class K93KeyboardAccessoryBar;

@interface K93GLESTerminalView : UIView <UIKeyInput>

@property (nonatomic, readonly) K93TerminalCore *terminalCore;
@property (nonatomic, readonly, strong) K93GLESContext *glesContext;
@property (nonatomic, readonly) NSInteger rows;
@property (nonatomic, readonly) NSInteger cols;
@property (nonatomic, readonly) CGFloat fontSize;
@property (nonatomic, readonly) NSInteger atlasWidth;
@property (nonatomic, readonly) NSInteger atlasHeight;
@property (nonatomic, readonly) size_t atlasVRAMBytes;
@property (nonatomic, readonly) NSInteger lastFrameDrawCalls;

/* Target FPS (default 60). */
@property (nonatomic, assign) NSInteger targetFPS;

/* Called when user types on software/hardware keyboard or accessory bar. */
@property (nonatomic, copy) void (^onUserInput)(NSData *bytes);

/* Optional programmable keyboard accessory bar (set as inputAccessoryView). */
@property (nonatomic, strong) K93KeyboardAccessoryBar *accessoryBar;
@property (nonatomic, strong, readwrite) UIView *customInputAccessoryView;

- (instancetype)initWithFrame:(CGRect)frame
                         rows:(NSInteger)rows
                         cols:(NSInteger)cols
              scrollbackLines:(NSInteger)scrollbackLines;

/* Feed VT/ANSI/UTF-8 bytes into the terminal state machine. */
- (void)feedData:(NSData *)data;
- (void)feedUTF8String:(NSString *)text;

/* Apply theme foreground/background/cursor colors (0xRRGGBBAA). */
- (void)applyThemeForegroundRGBA:(uint32_t)fgRGBA
                  backgroundRGBA:(uint32_t)bgRGBA
                      cursorRGBA:(uint32_t)cursorRGBA;

/* Scrollback navigation (positive = scroll up into history, 0 = live bottom). */
- (void)scrollByLines:(NSInteger)deltaLines;
- (void)scrollToBottom;

/* Reset terminal state. */
- (void)resetTerminal:(BOOL)hard;

/* Build or rebuild the 512x512 GL_ALPHA CoreText glyph atlas. */
- (BOOL)rebuildGlyphAtlasIfNeeded;

/* Lifecycle & explicit rendering / snapshot for previews. */
- (void)startRendering;
- (void)pauseRendering;
- (void)renderFrameNow;
- (UIImage *)snapshotImage;

@end
