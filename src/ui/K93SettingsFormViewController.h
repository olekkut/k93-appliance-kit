#import <UIKit/UIKit.h>
#import "K93Theme.h"
#import "K93OverlayViewController.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, K93FormRowType) {
    K93FormRowTypeToggle    = 0, /* UISwitch (value: NSNumber BOOL) */
    K93FormRowTypePicker    = 1, /* K93WheelRollerView sheet or inline picker (value: NSNumber index) */
    K93FormRowTypeText      = 2, /* UITextField (value: NSString) */
    K93FormRowTypeSecret    = 3, /* Masked UITextField + Show/Hide reveal toggle (value: NSString) */
    K93FormRowTypeSegmented = 4, /* UISegmentedControl (value: NSNumber index) */
    K93FormRowTypeNumber    = 5, /* K93NumberPickerSheetController numeric row (value: NSNumber integer) */
    K93FormRowTypeAction    = 6, /* Tappable action button row */
    K93FormRowTypeInfo      = 7  /* Static read-only key/value info row */
};

typedef NS_ENUM(NSInteger, K93FormPickerPresentation) {
    K93FormPickerPresentationSheet  = 0, /* Presents K93OptionPickerSheetController (K93WheelRollerView) */
    K93FormPickerPresentationInline = 1  /* Expands inline K93WheelRollerView row below cell */
};

typedef NS_ENUM(NSInteger, K93FormActionStyle) {
    K93FormActionStyleDefault     = 0,
    K93FormActionStylePrimary     = 1,
    K93FormActionStyleDestructive = 2
};

#pragma mark - K93OptionPickerSheetController

/*
 * K93OptionPickerSheetController
 * Zero-UIPickerView, zero-UIAlertController modal option picker built on
 * K93OverlayViewController and K93WheelRollerView.
 */
@interface K93OptionPickerSheetController : K93OverlayViewController

@property (nonatomic, copy, nullable) NSString *pickerTitle;
@property (nonatomic, copy, nullable) NSString *pickerMessage;
@property (nonatomic, copy) NSArray<NSString *> *options;
@property (nonatomic, assign) NSInteger selectedIndex;
@property (nonatomic, copy) NSString *confirmTitle;
@property (nonatomic, copy) NSString *cancelTitle;
@property (nonatomic, assign) CGFloat preferredWidth; /* default 360.0 */

@property (nonatomic, strong, readonly) K93WheelRollerView *pickerView;

@property (nonatomic, copy, nullable) void (^onConfirm)(NSInteger selectedIndex, NSString *selectedOption);
@property (nonatomic, copy, nullable) void (^onCancel)(void);

- (instancetype)initWithTitle:(nullable NSString *)title
                      message:(nullable NSString *)message
                      options:(NSArray<NSString *> *)options
                selectedIndex:(NSInteger)selectedIndex
                 confirmTitle:(nullable NSString *)confirmTitle
                        theme:(nullable K93Theme *)theme;

+ (instancetype)presentOptionPickerFrom:(UIViewController *)presenter
                                  title:(nullable NSString *)title
                                message:(nullable NSString *)message
                                options:(NSArray<NSString *> *)options
                          selectedIndex:(NSInteger)selectedIndex
                           confirmTitle:(nullable NSString *)confirmTitle
                                  theme:(nullable K93Theme *)theme
                              onConfirm:(void (^)(NSInteger selectedIndex, NSString *selectedOption))onConfirm;

@end

#pragma mark - K93FormRow & K93FormSection

@interface K93FormRow : NSObject

@property (nonatomic, copy) NSString *key;
@property (nonatomic, assign) K93FormRowType type;
@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy, nullable) NSString *subtitle;
@property (nonatomic, copy, nullable) NSString *iconName;
@property (nonatomic, assign) BOOL enabled; /* default YES */

@property (nonatomic, strong, nullable) id value;
@property (nonatomic, assign) BOOL boolValue;
@property (nonatomic, assign) NSInteger integerValue;
@property (nonatomic, copy, nullable) NSString *stringValue;

/* Text / Secret row configuration */
@property (nonatomic, copy, nullable) NSString *placeholder;
@property (nonatomic, assign) UIKeyboardType keyboardType;
@property (nonatomic, assign) UITextAutocapitalizationType autocapitalizationType;
@property (nonatomic, assign) UITextAutocorrectionType autocorrectionType;
@property (nonatomic, assign) UITextFieldViewMode clearButtonMode;
@property (nonatomic, assign) BOOL monospaceValue;
@property (nonatomic, assign) BOOL secretRevealed; /* default NO for K93FormRowTypeSecret */

/* Picker / Segmented row configuration */
@property (nonatomic, copy, nullable) NSArray<NSString *> *options;
@property (nonatomic, assign) K93FormPickerPresentation pickerPresentation;
@property (nonatomic, copy, nullable) NSString *pickerMessage;

/* Number row configuration */
@property (nonatomic, assign) NSInteger minimumValue;
@property (nonatomic, assign) NSInteger maximumValue;
@property (nonatomic, assign) NSInteger stepperStep;
@property (nonatomic, copy, nullable) NSString *unitLabel;

/* Action / Info row configuration */
@property (nonatomic, assign) K93FormActionStyle actionStyle;
@property (nonatomic, copy, nullable) NSString *detailText;
@property (nonatomic, assign) BOOL copyableOnTap; /* for K93FormRowTypeInfo */

/* Validation */
@property (nonatomic, assign) BOOL required;
@property (nonatomic, copy, nullable) NSString * _Nullable (^validator)(id _Nullable value);
@property (nonatomic, copy, nullable) NSString *validationError;

/* Callbacks */
@property (nonatomic, copy, nullable) void (^onValueChanged)(K93FormRow *row, id _Nullable newValue);
@property (nonatomic, copy, nullable) void (^onAction)(K93FormRow *row);

+ (instancetype)toggleRowWithKey:(NSString *)key
                           title:(NSString *)title
                           value:(BOOL)value
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange;

+ (instancetype)pickerRowWithKey:(NSString *)key
                           title:(NSString *)title
                         options:(NSArray<NSString *> *)options
                   selectedIndex:(NSInteger)selectedIndex
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange;

+ (instancetype)textRowWithKey:(NSString *)key
                         title:(NSString *)title
                         value:(nullable NSString *)value
                   placeholder:(nullable NSString *)placeholder
                  keyboardType:(UIKeyboardType)keyboardType
                      onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange;

+ (instancetype)secretRowWithKey:(NSString *)key
                           title:(NSString *)title
                           value:(nullable NSString *)value
                     placeholder:(nullable NSString *)placeholder
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange;

+ (instancetype)segmentedRowWithKey:(NSString *)key
                              title:(NSString *)title
                            options:(NSArray<NSString *> *)options
                      selectedIndex:(NSInteger)selectedIndex
                           onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange;

+ (instancetype)numberRowWithKey:(NSString *)key
                           title:(NSString *)title
                           value:(NSInteger)value
                             min:(NSInteger)minValue
                             max:(NSInteger)maxValue
                            step:(NSInteger)stepperStep
                            unit:(nullable NSString *)unitLabel
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange;

+ (instancetype)actionRowWithKey:(NSString *)key
                           title:(NSString *)title
                        iconName:(nullable NSString *)iconName
                           style:(K93FormActionStyle)style
                        onAction:(nullable void (^)(K93FormRow *row))onAction;

+ (instancetype)infoRowWithKey:(NSString *)key
                         title:(NSString *)title
                        detail:(nullable NSString *)detail;

@end

@interface K93FormSection : NSObject

@property (nonatomic, copy, nullable) NSString *title;
@property (nonatomic, copy, nullable) NSString *footer;
@property (nonatomic, copy) NSArray<K93FormRow *> *rows;

+ (instancetype)sectionWithTitle:(nullable NSString *)title
                          footer:(nullable NSString *)footer
                            rows:(NSArray<K93FormRow *> *)rows;

+ (instancetype)sectionWithTitle:(nullable NSString *)title
                            rows:(NSArray<K93FormRow *> *)rows;

@end

#pragma mark - K93SettingsFormViewController

@class K93SettingsFormViewController;

@protocol K93SettingsFormViewControllerDelegate <NSObject>
@optional
- (void)settingsForm:(K93SettingsFormViewController *)form
     didChangeRowKey:(NSString *)key
               value:(nullable id)newValue;
- (void)settingsForm:(K93SettingsFormViewController *)form
     didSubmitValues:(NSDictionary<NSString *, id> *)values;
- (void)settingsFormDidCancel:(K93SettingsFormViewController *)form;
@end

/*
 * K93SettingsFormViewController
 * Declarative schema-driven settings and configuration form controller.
 * iOS 8.4.1 / armv7 safe: zero UIAlertController, zero UIPickerView,
 * zero UIVisualEffectView, zero offscreen FBO drop shadows.
 */
@interface K93SettingsFormViewController : UIViewController

@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, copy) NSArray<K93FormSection *> *sections;
@property (nonatomic, strong, readonly) UITableView *tableView;
@property (nonatomic, assign) CGFloat topContentInset; /* default 0.0 */

/* Optional header / footer action bar inside form (nil hides bar/button) */
@property (nonatomic, copy, nullable) NSString *formTitle;
@property (nonatomic, copy, nullable) NSString *submitButtonTitle;
@property (nonatomic, copy, nullable) NSString *cancelButtonTitle;

@property (nonatomic, assign) BOOL validatesOnEdit; /* default YES */

@property (nonatomic, weak, nullable) id<K93SettingsFormViewControllerDelegate> delegate;
@property (nonatomic, copy, nullable) void (^onRowValueChanged)(K93FormRow *row, id _Nullable newValue);
@property (nonatomic, copy, nullable) void (^onSubmit)(NSDictionary<NSString *, id> *values);
@property (nonatomic, copy, nullable) void (^onCancel)(void);

- (instancetype)initWithTheme:(nullable K93Theme *)theme;
- (instancetype)initWithSections:(NSArray<K93FormSection *> *)sections
                           theme:(nullable K93Theme *)theme;

- (void)reloadForm;
- (nullable K93FormRow *)rowForKey:(NSString *)key;
- (nullable id)valueForKey:(NSString *)key;
- (void)setValue:(nullable id)value forKey:(NSString *)key;
- (NSDictionary<NSString *, id> *)allValues;

/* Validation */
- (BOOL)validateAllRows;
- (nullable NSString *)validateRowWithKey:(NSString *)key;
- (void)clearValidationErrors;
- (NSArray<NSString *> *)validationErrorKeys;

- (void)applyTheme:(K93Theme *)theme;

@end

NS_ASSUME_NONNULL_END
