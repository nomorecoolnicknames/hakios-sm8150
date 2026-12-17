/*
 * MiRemoteApp.m — Native iOS port of "Mi Пульт" (Xiaomi Mi Remote) for HakiOS / POCO X3 Pro (vayu)
 * Drives /dev/vayu-ir (SM8150 QUP0 SE1 1.92 MHz SPI IR blaster) directly via vayu_ir_proto & vayu_ir_db.
 * Compatible with both iOS 16.5 (arm64) and iOS 27 (arm64e.v1).
 */
#import <UIKit/UIKit.h>
#import "MiRemoteOnlineCustom.h"
#include "vayu_ir_db.h"
#include "vayu_ir_proto.h"

/* ---- Shared Styling & Persistence ---- */

static UIColor *MRTealColor(void) {
    return [UIColor colorWithRed:0.00 green:0.75 blue:0.65 alpha:1.0];
}

static UIColor *MRDarkTealColor(void) {
    return [UIColor colorWithRed:0.00 green:0.54 blue:0.48 alpha:1.0];
}

static UIColor *MRCardBg(void) {
    return [UIColor secondarySystemGroupedBackgroundColor];
}

static NSString *const kSavedRemotesKey = @"miremote_saved_v1";

@interface MRIRDispatcher : NSObject
+ (instancetype)shared;
- (BOOL)hwAvailable;
- (void)sendCode:(vayu_ir_code_t)code completion:(void (^)(int rc, size_t bytes, NSString *protoName))completion;
- (void)sendAC:(vayu_ac_state_t)state completion:(void (^)(int rc, size_t bytes))completion;
- (void)sendPronto:(NSString *)hex completion:(void (^)(int rc, size_t bytes, uint32_t carrierHz, size_t pulses))completion;
- (void)sendRawUS:(NSString *)usText freq:(uint32_t)freq completion:(void (^)(int rc, size_t bytes))completion;
@end

@implementation MRIRDispatcher {
    dispatch_queue_t _irQueue;
    uint8_t _toggleBit;
    UIImpactFeedbackGenerator *_haptic;
}

+ (instancetype)shared {
    static MRIRDispatcher *inst;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        inst = [[MRIRDispatcher alloc] init];
    });
    return inst;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _irQueue = dispatch_queue_create("com.hakios.miremote.ir", DISPATCH_QUEUE_SERIAL);
        _haptic = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
        [_haptic prepare];
    }
    return self;
}

- (BOOL)hwAvailable {
    return vayu_ir_hw_available() ? YES : NO;
}

- (void)pulseHaptic {
    dispatch_async(dispatch_get_main_queue(), ^{
        [self->_haptic impactOccurred];
        [self->_haptic prepare];
    });
}

- (void)sendCode:(vayu_ir_code_t)code completion:(void (^)(int, size_t, NSString *))completion {
    [self pulseHaptic];
    uint8_t tog = _toggleBit;
    _toggleBit ^= 1u;
    NSString *pname = [NSString stringWithUTF8String:vayu_ir_proto_name(code.proto)];
    dispatch_async(_irQueue, ^{
        size_t sent = 0;
        int rc = vayu_ir_send_code(&code, tog, &sent);
        if (completion) {
            dispatch_async(dispatch_get_main_queue(), ^{
                completion(rc, sent, pname);
            });
        }
    });
}

- (void)sendAC:(vayu_ac_state_t)state completion:(void (^)(int, size_t))completion {
    [self pulseHaptic];
    dispatch_async(_irQueue, ^{
        size_t sent = 0;
        int rc = vayu_ir_send_ac(&state, &sent);
        if (completion) {
            dispatch_async(dispatch_get_main_queue(), ^{
                completion(rc, sent);
            });
        }
    });
}

- (void)sendPronto:(NSString *)hex completion:(void (^)(int, size_t, uint32_t, size_t))completion {
    [self pulseHaptic];
    NSString *copy = [hex copy];
    dispatch_async(_irQueue, ^{
        vayu_ir_pulses_t pulses;
        int rc = vayu_ir_parse_pronto([copy UTF8String], &pulses);
        size_t sent = 0;
        uint32_t hz = 0;
        size_t cnt = 0;
        if (rc == 0) {
            hz = pulses.carrier_hz;
            cnt = pulses.count;
            rc = vayu_ir_send_pulses(&pulses, &sent);
        }
        if (completion) {
            dispatch_async(dispatch_get_main_queue(), ^{
                completion(rc, sent, hz, cnt);
            });
        }
    });
}

- (void)sendRawUS:(NSString *)usText freq:(uint32_t)freq completion:(void (^)(int, size_t))completion {
    [self pulseHaptic];
    NSString *copy = [usText copy];
    dispatch_async(_irQueue, ^{
        vayu_ir_pulses_t pulses;
        int rc = vayu_ir_parse_raw_us([copy UTF8String] ?: "", freq, 1u, 3u, &pulses);
        size_t sent = 0;
        if (rc == 0) {
            rc = vayu_ir_send_pulses(&pulses, &sent);
        }
        if (completion) {
            dispatch_async(dispatch_get_main_queue(), ^{
                completion(rc, sent);
            });
        }
    });
}
@end

/* ---- Saved Remote Store ---- */

@interface MRSavedStore : NSObject
+ (NSMutableArray<NSDictionary *> *)loadRemotes;
+ (void)saveRemotes:(NSArray<NSDictionary *> *)remotes;
+ (void)addPreset:(const mr_preset_t *)preset customName:(NSString *)name;
@end

@implementation MRSavedStore
+ (NSMutableArray<NSDictionary *> *)loadRemotes {
    NSArray *raw = [[NSUserDefaults standardUserDefaults] arrayForKey:kSavedRemotesKey];
    if (raw.count > 0) {
        return [raw mutableCopy];
    }
    /* First-launch starter set so user can test right away */
    NSMutableArray *defaults = [NSMutableArray arrayWithArray:@[
        @{ @"id": @"tv_samsung_1", @"name": @"Телевизор Samsung" },
        @{ @"id": @"tv_lg_1",      @"name": @"Телевизор LG" },
        @{ @"id": @"ac_midea",     @"name": @"Кондиционер Midea / Ballu" },
        @{ @"id": @"led_24key",    @"name": @"RGB-лента (24 кнопки)" },
    ]];
    [self saveRemotes:defaults];
    return defaults;
}

+ (void)saveRemotes:(NSArray<NSDictionary *> *)remotes {
    [[NSUserDefaults standardUserDefaults] setObject:remotes forKey:kSavedRemotesKey];
    [[NSUserDefaults standardUserDefaults] synchronize];
}

+ (void)addPreset:(const mr_preset_t *)preset customName:(NSString *)name {
    if (!preset) return;
    NSMutableArray *arr = [self loadRemotes];
    NSString *pid = [NSString stringWithUTF8String:preset->preset_id];
    NSString *title = name.length > 0 ? name
        : [NSString stringWithFormat:@"%s · %s",
           mr_category_name_ru(preset->category), preset->brand];
    [arr insertObject:@{ @"id": pid, @"name": title } atIndex:0];
    [self saveRemotes:arr];
}
@end

/* ---- UI Helpers ---- */

static UIButton *MRMakePillButton(NSString *title, NSString *sfSymbol, UIColor *bg, UIColor *fg, CGFloat radius) {
    UIButton *b = [UIButton buttonWithType:UIButtonTypeSystem];
    b.translatesAutoresizingMaskIntoConstraints = NO;
    b.backgroundColor = bg;
    b.tintColor = fg;
    [b setTitleColor:fg forState:UIControlStateNormal];
    b.layer.cornerRadius = radius;
    b.layer.masksToBounds = YES;
    b.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    b.titleLabel.adjustsFontSizeToFitWidth = YES;
    b.titleLabel.minimumScaleFactor = 0.72;
    if (sfSymbol.length > 0) {
        UIImageSymbolConfiguration *cfg = [UIImageSymbolConfiguration configurationWithPointSize:19 weight:UIImageSymbolWeightSemibold];
        UIImage *img = [UIImage systemImageNamed:sfSymbol withConfiguration:cfg];
        if (img) {
            [b setImage:img forState:UIControlStateNormal];
        }
    }
    if (title.length > 0) {
        [b setTitle:title forState:UIControlStateNormal];
    }
    return b;
}

/* ---- IR Pulse Indicator Pill ---- */

@interface MRStatusBar : UIView
@property (nonatomic, strong) UIView *dot;
@property (nonatomic, strong) UILabel *label;
- (void)flashMessage:(NSString *)msg ok:(BOOL)ok;
- (void)refreshIdle;
@end

@implementation MRStatusBar
- (instancetype)init {
    self = [super init];
    if (self) {
        self.translatesAutoresizingMaskIntoConstraints = NO;
        self.backgroundColor = MRCardBg();
        self.layer.cornerRadius = 14;

        _dot = [[UIView alloc] init];
        _dot.translatesAutoresizingMaskIntoConstraints = NO;
        _dot.layer.cornerRadius = 5;
        [self addSubview:_dot];

        _label = [[UILabel alloc] init];
        _label.translatesAutoresizingMaskIntoConstraints = NO;
        _label.font = [UIFont monospacedDigitSystemFontOfSize:12 weight:UIFontWeightMedium];
        _label.textColor = [UIColor secondaryLabelColor];
        _label.numberOfLines = 1;
        [self addSubview:_label];

        [NSLayoutConstraint activateConstraints:@[
            [self.heightAnchor constraintEqualToConstant:36],
            [_dot.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:12],
            [_dot.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [_dot.widthAnchor constraintEqualToConstant:10],
            [_dot.heightAnchor constraintEqualToConstant:10],
            [_label.leadingAnchor constraintEqualToAnchor:_dot.trailingAnchor constant:8],
            [_label.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-12],
            [_label.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
        ]];
        [self refreshIdle];
    }
    return self;
}

- (void)refreshIdle {
    if ([[MRIRDispatcher shared] hwAvailable]) {
        _dot.backgroundColor = MRTealColor();
        _label.text = @"ИК-бластер активен · /dev/vayu-ir (1.92 МГц)";
    } else {
        _dot.backgroundColor = [UIColor systemOrangeColor];
        _label.text = @"ИК-порт не активирован (демо · нужен vayu_ir=1)";
    }
}

- (void)flashMessage:(NSString *)msg ok:(BOOL)ok {
    _dot.backgroundColor = ok ? [UIColor systemCyanColor] : [UIColor systemOrangeColor];
    _label.text = msg;
    _dot.transform = CGAffineTransformMakeScale(1.5, 1.5);
    [UIView animateWithDuration:0.28 animations:^{
        self->_dot.transform = CGAffineTransformIdentity;
        self->_dot.backgroundColor = ok ? MRTealColor() : [UIColor systemOrangeColor];
    }];
}
@end

/* ---- 1. Standard TV / STB / Audio / Projector / Fan / Camera Remote VC ---- */

@interface MRRemoteViewController : UIViewController
- (instancetype)initWithPreset:(const mr_preset_t *)preset title:(NSString *)title;
@end

@implementation MRRemoteViewController {
    const mr_preset_t *_preset;
    NSString *_remoteTitle;
    MRStatusBar *_statusBar;
    UIStackView *_numpadStack;
    BOOL _numpadVisible;
}

- (instancetype)initWithPreset:(const mr_preset_t *)preset title:(NSString *)title {
    self = [super init];
    if (self) {
        _preset = preset;
        _remoteTitle = [title copy];
    }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = _remoteTitle;
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIScrollView *scroll = [[UIScrollView alloc] init];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:scroll];

    UIStackView *root = [[UIStackView alloc] init];
    root.translatesAutoresizingMaskIntoConstraints = NO;
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 16;
    [scroll addSubview:root];

    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
        [root.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:14],
        [root.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor constant:18],
        [root.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor constant:-18],
        [root.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-24],
    ]];

    _statusBar = [[MRStatusBar alloc] init];
    [root addArrangedSubview:_statusBar];

    if (_preset->category == MR_CAT_CAMERA) {
        [self buildCameraUI:root];
        return;
    }

    /* Row 1: Power, Source, Mute */
    UIStackView *topRow = [[UIStackView alloc] init];
    topRow.axis = UILayoutConstraintAxisHorizontal;
    topRow.distribution = UIStackViewDistributionFillEqually;
    topRow.spacing = 14;
    [topRow addArrangedSubview:[self keyButton:MR_KEY_POWER title:@"Питание" symbol:@"power"
                                            bg:[UIColor systemRedColor] fg:[UIColor whiteColor] height:56]];
    [topRow addArrangedSubview:[self keyButton:MR_KEY_SOURCE title:@"Вход" symbol:@"rectangle.portrait.and.arrow.right"
                                            bg:MRCardBg() fg:[UIColor labelColor] height:56]];
    [topRow addArrangedSubview:[self keyButton:MR_KEY_MUTE title:@"Звук" symbol:@"speaker.slash.fill"
                                            bg:MRCardBg() fg:[UIColor labelColor] height:56]];
    [root addArrangedSubview:topRow];

    /* Row 2: Vol rocker | Home/Menu/Back | Ch rocker */
    UIStackView *midRow = [[UIStackView alloc] init];
    midRow.axis = UILayoutConstraintAxisHorizontal;
    midRow.distribution = UIStackViewDistributionFillEqually;
    midRow.spacing = 14;

    UIStackView *volCol = [self rockerColumnTitle:@"ГРОМК" upKey:MR_KEY_VOL_UP downKey:MR_KEY_VOL_DOWN];
    UIStackView *navCol = [[UIStackView alloc] init];
    navCol.axis = UILayoutConstraintAxisVertical;
    navCol.distribution = UIStackViewDistributionFillEqually;
    navCol.spacing = 10;
    [navCol addArrangedSubview:[self keyButton:MR_KEY_HOME title:@"Домой" symbol:@"house.fill"
                                            bg:MRCardBg() fg:[UIColor labelColor] height:46]];
    [navCol addArrangedSubview:[self keyButton:MR_KEY_MENU title:@"Меню" symbol:@"line.3.horizontal"
                                            bg:MRCardBg() fg:[UIColor labelColor] height:46]];
    [navCol addArrangedSubview:[self keyButton:MR_KEY_BACK title:@"Назад" symbol:@"arrow.uturn.backward"
                                            bg:MRCardBg() fg:[UIColor labelColor] height:46]];
    UIStackView *chCol = [self rockerColumnTitle:@"КАНАЛ" upKey:MR_KEY_CH_UP downKey:MR_KEY_CH_DOWN];

    [midRow addArrangedSubview:volCol];
    [midRow addArrangedSubview:navCol];
    [midRow addArrangedSubview:chCol];
    [root addArrangedSubview:midRow];

    /* Row 3: Authentic Mi Remote Circular D-Pad */
    UIView *dpadWrap = [[UIView alloc] init];
    dpadWrap.translatesAutoresizingMaskIntoConstraints = NO;
    [dpadWrap.heightAnchor constraintEqualToConstant:216].active = YES;

    UIView *circle = [[UIView alloc] init];
    circle.translatesAutoresizingMaskIntoConstraints = NO;
    circle.backgroundColor = MRCardBg();
    circle.layer.cornerRadius = 104;
    [dpadWrap addSubview:circle];

    UIButton *bUp    = [self keyButton:MR_KEY_UP    title:@"" symbol:@"chevron.up"    bg:[UIColor clearColor] fg:[UIColor labelColor] height:50];
    UIButton *bDown  = [self keyButton:MR_KEY_DOWN  title:@"" symbol:@"chevron.down"  bg:[UIColor clearColor] fg:[UIColor labelColor] height:50];
    UIButton *bLeft  = [self keyButton:MR_KEY_LEFT  title:@"" symbol:@"chevron.left"  bg:[UIColor clearColor] fg:[UIColor labelColor] height:50];
    UIButton *bRight = [self keyButton:MR_KEY_RIGHT title:@"" symbol:@"chevron.right" bg:[UIColor clearColor] fg:[UIColor labelColor] height:50];
    UIButton *bOk    = [self keyButton:MR_KEY_OK    title:@"OK" symbol:@"" bg:MRTealColor() fg:[UIColor whiteColor] height:72];
    bOk.layer.cornerRadius = 36;

    for (UIView *v in @[bUp, bDown, bLeft, bRight, bOk]) [circle addSubview:v];

    [NSLayoutConstraint activateConstraints:@[
        [circle.centerXAnchor constraintEqualToAnchor:dpadWrap.centerXAnchor],
        [circle.centerYAnchor constraintEqualToAnchor:dpadWrap.centerYAnchor],
        [circle.widthAnchor constraintEqualToConstant:208],
        [circle.heightAnchor constraintEqualToConstant:208],

        [bOk.centerXAnchor constraintEqualToAnchor:circle.centerXAnchor],
        [bOk.centerYAnchor constraintEqualToAnchor:circle.centerYAnchor],
        [bOk.widthAnchor constraintEqualToConstant:72],

        [bUp.centerXAnchor constraintEqualToAnchor:circle.centerXAnchor],
        [bUp.topAnchor constraintEqualToAnchor:circle.topAnchor constant:8],
        [bUp.widthAnchor constraintEqualToConstant:64],

        [bDown.centerXAnchor constraintEqualToAnchor:circle.centerXAnchor],
        [bDown.bottomAnchor constraintEqualToAnchor:circle.bottomAnchor constant:-8],
        [bDown.widthAnchor constraintEqualToConstant:64],

        [bLeft.leadingAnchor constraintEqualToAnchor:circle.leadingAnchor constant:8],
        [bLeft.centerYAnchor constraintEqualToAnchor:circle.centerYAnchor],
        [bLeft.widthAnchor constraintEqualToConstant:54],

        [bRight.trailingAnchor constraintEqualToAnchor:circle.trailingAnchor constant:-8],
        [bRight.centerYAnchor constraintEqualToAnchor:circle.centerYAnchor],
        [bRight.widthAnchor constraintEqualToConstant:54],
    ]];
    [root addArrangedSubview:dpadWrap];

    /* Row 4: Media + Numpad toggle */
    UIStackView *mediaRow = [[UIStackView alloc] init];
    mediaRow.axis = UILayoutConstraintAxisHorizontal;
    mediaRow.distribution = UIStackViewDistributionFillEqually;
    mediaRow.spacing = 12;
    [mediaRow addArrangedSubview:[self keyButton:MR_KEY_PLAY_PAUSE title:@"Плей" symbol:@"playpause.fill"
                                              bg:MRCardBg() fg:[UIColor labelColor] height:48]];
    [mediaRow addArrangedSubview:[self keyButton:MR_KEY_STOP title:@"Стоп" symbol:@"stop.fill"
                                              bg:MRCardBg() fg:[UIColor labelColor] height:48]];
    UIButton *numToggle = MRMakePillButton(@"123", @"number", MRCardBg(), MRTealColor(), 16);
    [numToggle.heightAnchor constraintEqualToConstant:48].active = YES;
    [numToggle addTarget:self action:@selector(toggleNumpad) forControlEvents:UIControlEventTouchUpInside];
    [mediaRow addArrangedSubview:numToggle];
    [root addArrangedSubview:mediaRow];

    /* Collapsible Numpad 1-9, 0 */
    _numpadStack = [[UIStackView alloc] init];
    _numpadStack.axis = UILayoutConstraintAxisVertical;
    _numpadStack.spacing = 10;
    _numpadStack.hidden = YES;

    mr_key_t grid[4][3] = {
        { MR_KEY_NUM_1, MR_KEY_NUM_2, MR_KEY_NUM_3 },
        { MR_KEY_NUM_4, MR_KEY_NUM_5, MR_KEY_NUM_6 },
        { MR_KEY_NUM_7, MR_KEY_NUM_8, MR_KEY_NUM_9 },
        { MR_KEY_COUNT, MR_KEY_NUM_0, MR_KEY_COUNT },
    };
    NSString *labels[4][3] = {
        { @"1", @"2", @"3" },
        { @"4", @"5", @"6" },
        { @"7", @"8", @"9" },
        { @"",  @"0", @""  },
    };
    for (int r = 0; r < 4; r++) {
        UIStackView *row = [[UIStackView alloc] init];
        row.axis = UILayoutConstraintAxisHorizontal;
        row.distribution = UIStackViewDistributionFillEqually;
        row.spacing = 10;
        for (int c = 0; c < 3; c++) {
            if (grid[r][c] == MR_KEY_COUNT) {
                [row addArrangedSubview:[[UIView alloc] init]];
            } else {
                [row addArrangedSubview:[self keyButton:grid[r][c] title:labels[r][c] symbol:@""
                                                     bg:MRCardBg() fg:[UIColor labelColor] height:48]];
            }
        }
        [_numpadStack addArrangedSubview:row];
    }
    [root addArrangedSubview:_numpadStack];
}

- (void)buildCameraUI:(UIStackView *)root {
    UIButton *shutter = [self keyButton:MR_KEY_SHUTTER title:@"  Спуск затвора" symbol:@"camera.aperture"
                                     bg:MRTealColor() fg:[UIColor whiteColor] height:84];
    shutter.titleLabel.font = [UIFont systemFontOfSize:20 weight:UIFontWeightBold];
    [root addArrangedSubview:shutter];

    if (mr_preset_lookup_key(_preset, MR_KEY_SHUTTER_2S) != NULL) {
        UIButton *delay = [self keyButton:MR_KEY_SHUTTER_2S title:@"  Таймер 2 сек" symbol:@"timer"
                                       bg:MRCardBg() fg:[UIColor labelColor] height:60];
        [root addArrangedSubview:delay];
    }
}

- (UIStackView *)rockerColumnTitle:(NSString *)label upKey:(mr_key_t)upKey downKey:(mr_key_t)downKey {
    UIView *card = [[UIView alloc] init];
    card.translatesAutoresizingMaskIntoConstraints = NO;
    card.backgroundColor = MRCardBg();
    card.layer.cornerRadius = 22;

    UIStackView *col = [[UIStackView alloc] init];
    col.translatesAutoresizingMaskIntoConstraints = NO;
    col.axis = UILayoutConstraintAxisVertical;
    col.distribution = UIStackViewDistributionFill;

    UIButton *bUp = [self keyButton:upKey title:@"" symbol:@"plus" bg:[UIColor clearColor] fg:[UIColor labelColor] height:58];
    UILabel *mid = [[UILabel alloc] init];
    mid.text = label;
    mid.textAlignment = NSTextAlignmentCenter;
    mid.font = [UIFont systemFontOfSize:11 weight:UIFontWeightBold];
    mid.textColor = [UIColor secondaryLabelColor];
    UIButton *bDn = [self keyButton:downKey title:@"" symbol:@"minus" bg:[UIColor clearColor] fg:[UIColor labelColor] height:58];

    [col addArrangedSubview:bUp];
    [col addArrangedSubview:mid];
    [col addArrangedSubview:bDn];
    [card addSubview:col];

    [NSLayoutConstraint activateConstraints:@[
        [col.topAnchor constraintEqualToAnchor:card.topAnchor constant:4],
        [col.leadingAnchor constraintEqualToAnchor:card.leadingAnchor],
        [col.trailingAnchor constraintEqualToAnchor:card.trailingAnchor],
        [col.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-4],
    ]];

    UIStackView *wrap = [[UIStackView alloc] initWithArrangedSubviews:@[card]];
    wrap.axis = UILayoutConstraintAxisVertical;
    return wrap;
}

- (UIButton *)keyButton:(mr_key_t)key title:(NSString *)title symbol:(NSString *)symbol
                     bg:(UIColor *)bg fg:(UIColor *)fg height:(CGFloat)h {
    const vayu_ir_code_t *code = mr_preset_lookup_key(_preset, key);
    UIButton *b = MRMakePillButton(title, symbol, bg, fg, 18);
    [b.heightAnchor constraintEqualToConstant:h].active = YES;
    b.tag = (NSInteger)key;
    b.enabled = (code != NULL);
    b.alpha = (code != NULL) ? 1.0 : 0.30;
    [b addTarget:self action:@selector(onKeyTap:) forControlEvents:UIControlEventTouchUpInside];
    return b;
}

- (void)toggleNumpad {
    _numpadVisible = !_numpadVisible;
    _numpadStack.hidden = !_numpadVisible;
}

- (void)onKeyTap:(UIButton *)sender {
    mr_key_t key = (mr_key_t)sender.tag;
    const vayu_ir_code_t *code = mr_preset_lookup_key(_preset, key);
    if (!code) return;
    __weak typeof(self) weakSelf = self;
    [[MRIRDispatcher shared] sendCode:*code completion:^(int rc, size_t bytes, NSString *protoName) {
        typeof(self) s = weakSelf;
        if (!s) return;
        NSString *msg = (rc == 0)
            ? [NSString stringWithFormat:@"Отправлено: %s (%@ · %zu Б)", mr_key_label_ru(key), protoName, bytes]
            : [NSString stringWithFormat:@"Тест (нет /dev/vayu-ir): %@ · %zu Б", protoName, bytes];
        [s->_statusBar flashMessage:msg ok:(rc == 0)];
    }];
}
@end

/* ---- 2. Stateful Air Conditioner (HVAC) Remote VC ---- */

@interface MRACViewController : UIViewController
- (instancetype)initWithPreset:(const mr_preset_t *)preset title:(NSString *)title;
@end

@implementation MRACViewController {
    const mr_preset_t *_preset;
    NSString *_remoteTitle;
    vayu_ac_state_t _st;
    MRStatusBar *_statusBar;
    UILabel *_tempLabel;
    UILabel *_metaLabel;
    UISegmentedControl *_modeSeg;
    UIButton *_powerBtn;
    UIButton *_fanBtn;
    UIButton *_swingBtn;
    UIButton *_turboBtn;
    UIButton *_sleepBtn;
}

- (instancetype)initWithPreset:(const mr_preset_t *)preset title:(NSString *)title {
    self = [super init];
    if (self) {
        _preset = preset;
        _remoteTitle = [title copy];
        memset(&_st, 0, sizeof(_st));
        _st.brand = preset->ac_brand;
        _st.power = true;
        _st.mode = VAYU_AC_MODE_COOL;
        _st.fan = VAYU_AC_FAN_AUTO;
        _st.temp_c = 22;
    }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = _remoteTitle;
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIStackView *root = [[UIStackView alloc] init];
    root.translatesAutoresizingMaskIntoConstraints = NO;
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 16;
    [self.view addSubview:root];

    [NSLayoutConstraint activateConstraints:@[
        [root.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:14],
        [root.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:18],
        [root.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-18],
    ]];

    _statusBar = [[MRStatusBar alloc] init];
    [root addArrangedSubview:_statusBar];

    /* LCD Display Card */
    UIView *lcd = [[UIView alloc] init];
    lcd.translatesAutoresizingMaskIntoConstraints = NO;
    lcd.backgroundColor = MRDarkTealColor();
    lcd.layer.cornerRadius = 24;
    [lcd.heightAnchor constraintEqualToConstant:164].active = YES;

    _tempLabel = [[UILabel alloc] init];
    _tempLabel.translatesAutoresizingMaskIntoConstraints = NO;
    _tempLabel.font = [UIFont monospacedDigitSystemFontOfSize:64 weight:UIFontWeightLight];
    _tempLabel.textColor = [UIColor whiteColor];
    _tempLabel.textAlignment = NSTextAlignmentCenter;
    [lcd addSubview:_tempLabel];

    _metaLabel = [[UILabel alloc] init];
    _metaLabel.translatesAutoresizingMaskIntoConstraints = NO;
    _metaLabel.font = [UIFont systemFontOfSize:14 weight:UIFontWeightMedium];
    _metaLabel.textColor = [[UIColor whiteColor] colorWithAlphaComponent:0.88];
    _metaLabel.textAlignment = NSTextAlignmentCenter;
    [lcd addSubview:_metaLabel];

    [NSLayoutConstraint activateConstraints:@[
        [_tempLabel.centerXAnchor constraintEqualToAnchor:lcd.centerXAnchor],
        [_tempLabel.topAnchor constraintEqualToAnchor:lcd.topAnchor constant:24],
        [_metaLabel.leadingAnchor constraintEqualToAnchor:lcd.leadingAnchor constant:16],
        [_metaLabel.trailingAnchor constraintEqualToAnchor:lcd.trailingAnchor constant:-16],
        [_metaLabel.bottomAnchor constraintEqualToAnchor:lcd.bottomAnchor constant:-20],
    ]];
    [root addArrangedSubview:lcd];

    /* Temp - / Power / Temp + */
    UIStackView *tempRow = [[UIStackView alloc] init];
    tempRow.axis = UILayoutConstraintAxisHorizontal;
    tempRow.distribution = UIStackViewDistributionFillEqually;
    tempRow.spacing = 12;

    UIButton *bMinus = MRMakePillButton(@"− 1°", @"", MRCardBg(), [UIColor labelColor], 18);
    [bMinus.heightAnchor constraintEqualToConstant:60].active = YES;
    bMinus.titleLabel.font = [UIFont systemFontOfSize:22 weight:UIFontWeightSemibold];
    [bMinus addTarget:self action:@selector(onTempDown) forControlEvents:UIControlEventTouchUpInside];

    _powerBtn = MRMakePillButton(@"", @"power", [UIColor systemRedColor], [UIColor whiteColor], 18);
    [_powerBtn.heightAnchor constraintEqualToConstant:60].active = YES;
    [_powerBtn addTarget:self action:@selector(onPower) forControlEvents:UIControlEventTouchUpInside];

    UIButton *bPlus = MRMakePillButton(@"+ 1°", @"", MRCardBg(), [UIColor labelColor], 18);
    [bPlus.heightAnchor constraintEqualToConstant:60].active = YES;
    bPlus.titleLabel.font = [UIFont systemFontOfSize:22 weight:UIFontWeightSemibold];
    [bPlus addTarget:self action:@selector(onTempUp) forControlEvents:UIControlEventTouchUpInside];

    [tempRow addArrangedSubview:bMinus];
    [tempRow addArrangedSubview:_powerBtn];
    [tempRow addArrangedSubview:bPlus];
    [root addArrangedSubview:tempRow];

    /* Mode Segmented Control */
    _modeSeg = [[UISegmentedControl alloc] initWithItems:@[@"Авто", @"Холод", @"Сушка", @"Вент", @"Тепло"]];
    _modeSeg.selectedSegmentIndex = (NSInteger)_st.mode;
    [_modeSeg addTarget:self action:@selector(onModeChanged) forControlEvents:UIControlEventValueChanged];
    [root addArrangedSubview:_modeSeg];

    /* Feature Toggles: Fan, Swing, Turbo, Sleep */
    UIStackView *r1 = [[UIStackView alloc] init];
    r1.axis = UILayoutConstraintAxisHorizontal;
    r1.distribution = UIStackViewDistributionFillEqually;
    r1.spacing = 12;
    _fanBtn = MRMakePillButton(@" Вентилятор", @"wind", MRCardBg(), [UIColor labelColor], 16);
    [_fanBtn.heightAnchor constraintEqualToConstant:52].active = YES;
    [_fanBtn addTarget:self action:@selector(onFan) forControlEvents:UIControlEventTouchUpInside];
    _swingBtn = MRMakePillButton(@" Жалюзи", @"arrow.up.and.down", MRCardBg(), [UIColor labelColor], 16);
    [_swingBtn.heightAnchor constraintEqualToConstant:52].active = YES;
    [_swingBtn addTarget:self action:@selector(onSwing) forControlEvents:UIControlEventTouchUpInside];
    [r1 addArrangedSubview:_fanBtn];
    [r1 addArrangedSubview:_swingBtn];
    [root addArrangedSubview:r1];

    UIStackView *r2 = [[UIStackView alloc] init];
    r2.axis = UILayoutConstraintAxisHorizontal;
    r2.distribution = UIStackViewDistributionFillEqually;
    r2.spacing = 12;
    _turboBtn = MRMakePillButton(@" Турбо", @"bolt.fill", MRCardBg(), [UIColor labelColor], 16);
    [_turboBtn.heightAnchor constraintEqualToConstant:52].active = YES;
    [_turboBtn addTarget:self action:@selector(onTurbo) forControlEvents:UIControlEventTouchUpInside];
    _sleepBtn = MRMakePillButton(@" Сон", @"moon.fill", MRCardBg(), [UIColor labelColor], 16);
    [_sleepBtn.heightAnchor constraintEqualToConstant:52].active = YES;
    [_sleepBtn addTarget:self action:@selector(onSleep) forControlEvents:UIControlEventTouchUpInside];
    [r2 addArrangedSubview:_turboBtn];
    [r2 addArrangedSubview:_sleepBtn];
    [root addArrangedSubview:r2];

    [self updateLCD];
}

- (void)updateLCD {
    static NSString *const modes[] = { @"Авто", @"Охлаждение", @"Осушение", @"Вентилятор", @"Обогрев" };
    static NSString *const fans[]  = { @"Авто", @"Низк", @"Сред", @"Выс" };
    _tempLabel.text = _st.power ? [NSString stringWithFormat:@"%d°C", _st.temp_c] : @"ВЫКЛ";
    _metaLabel.text = _st.power
        ? [NSString stringWithFormat:@"%@ · Вент: %@%@%@%@",
           modes[_st.mode], fans[_st.fan],
           _st.swing ? @" · Жалюзи" : @"",
           _st.turbo ? @" · Турбо" : @"",
           _st.sleep_mode ? @" · Сон" : @""]
        : [NSString stringWithFormat:@"%s · Нажмите Питание", vayu_ac_brand_name(_st.brand)];
    _powerBtn.backgroundColor = _st.power ? [UIColor systemRedColor] : MRTealColor();
    _swingBtn.backgroundColor = _st.swing ? MRTealColor() : MRCardBg();
    _swingBtn.tintColor = _st.swing ? [UIColor whiteColor] : [UIColor labelColor];
    [_swingBtn setTitleColor:_swingBtn.tintColor forState:UIControlStateNormal];
    _turboBtn.backgroundColor = _st.turbo ? MRTealColor() : MRCardBg();
    _turboBtn.tintColor = _st.turbo ? [UIColor whiteColor] : [UIColor labelColor];
    [_turboBtn setTitleColor:_turboBtn.tintColor forState:UIControlStateNormal];
    _sleepBtn.backgroundColor = _st.sleep_mode ? MRTealColor() : MRCardBg();
    _sleepBtn.tintColor = _st.sleep_mode ? [UIColor whiteColor] : [UIColor labelColor];
    [_sleepBtn setTitleColor:_sleepBtn.tintColor forState:UIControlStateNormal];
}

- (void)transmitState {
    [self updateLCD];
    __weak typeof(self) weakSelf = self;
    [[MRIRDispatcher shared] sendAC:_st completion:^(int rc, size_t bytes) {
        typeof(self) s = weakSelf;
        if (!s) return;
        NSString *msg = (rc == 0)
            ? [NSString stringWithFormat:@"HVAC %s отправлен (%zu Б)", vayu_ac_brand_name(s->_st.brand), bytes]
            : [NSString stringWithFormat:@"Тест HVAC (нет /dev/vayu-ir) · %zu Б", bytes];
        [s->_statusBar flashMessage:msg ok:(rc == 0)];
    }];
}

- (void)onPower       { _st.power = !_st.power; [self transmitState]; }
- (void)onTempUp      { _st.power = true; if (_st.temp_c < 30) _st.temp_c++; [self transmitState]; }
- (void)onTempDown    { _st.power = true; if (_st.temp_c > 16) _st.temp_c--; [self transmitState]; }
- (void)onModeChanged { _st.power = true; _st.mode = (vayu_ac_mode_t)_modeSeg.selectedSegmentIndex; [self transmitState]; }
- (void)onFan         { _st.power = true; _st.fan = (vayu_ac_fan_t)((_st.fan + 1) % 4); [self transmitState]; }
- (void)onSwing       { _st.power = true; _st.swing = !_st.swing; [self transmitState]; }
- (void)onTurbo       { _st.power = true; _st.turbo = !_st.turbo; [self transmitState]; }
- (void)onSleep       { _st.power = true; _st.sleep_mode = !_st.sleep_mode; [self transmitState]; }
@end

/* ---- 3. RGB LED Strip Remote VC ---- */

@interface MRLEDViewController : UIViewController
- (instancetype)initWithPreset:(const mr_preset_t *)preset title:(NSString *)title;
@end

@implementation MRLEDViewController {
    const mr_preset_t *_preset;
    NSString *_remoteTitle;
    MRStatusBar *_statusBar;
}

- (instancetype)initWithPreset:(const mr_preset_t *)preset title:(NSString *)title {
    self = [super init];
    if (self) { _preset = preset; _remoteTitle = [title copy]; }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = _remoteTitle;
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIStackView *root = [[UIStackView alloc] init];
    root.translatesAutoresizingMaskIntoConstraints = NO;
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 14;
    [self.view addSubview:root];

    [NSLayoutConstraint activateConstraints:@[
        [root.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:14],
        [root.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:18],
        [root.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-18],
    ]];

    _statusBar = [[MRStatusBar alloc] init];
    [root addArrangedSubview:_statusBar];

    UIStackView *top = [[UIStackView alloc] init];
    top.distribution = UIStackViewDistributionFillEqually;
    top.spacing = 10;
    [top addArrangedSubview:[self btn:MR_KEY_LED_BRI_UP t:@"Ярк +" bg:MRCardBg() fg:[UIColor labelColor]]];
    [top addArrangedSubview:[self btn:MR_KEY_LED_BRI_DN t:@"Ярк −" bg:MRCardBg() fg:[UIColor labelColor]]];
    [top addArrangedSubview:[self btn:MR_KEY_LED_OFF    t:@"ВЫКЛ"  bg:[UIColor darkGrayColor] fg:[UIColor whiteColor]]];
    [top addArrangedSubview:[self btn:MR_KEY_LED_ON     t:@"ВКЛ"   bg:[UIColor systemRedColor] fg:[UIColor whiteColor]]];
    [root addArrangedSubview:top];

    UIStackView *c1 = [[UIStackView alloc] init];
    c1.distribution = UIStackViewDistributionFillEqually;
    c1.spacing = 10;
    [c1 addArrangedSubview:[self btn:MR_KEY_LED_RED    t:@"R" bg:[UIColor systemRedColor]   fg:[UIColor whiteColor]]];
    [c1 addArrangedSubview:[self btn:MR_KEY_LED_GREEN  t:@"G" bg:[UIColor systemGreenColor] fg:[UIColor whiteColor]]];
    [c1 addArrangedSubview:[self btn:MR_KEY_LED_BLUE   t:@"B" bg:[UIColor systemBlueColor]  fg:[UIColor whiteColor]]];
    [c1 addArrangedSubview:[self btn:MR_KEY_LED_WHITE  t:@"W" bg:[UIColor whiteColor]       fg:[UIColor blackColor]]];
    [root addArrangedSubview:c1];

    UIStackView *c2 = [[UIStackView alloc] init];
    c2.distribution = UIStackViewDistributionFillEqually;
    c2.spacing = 10;
    [c2 addArrangedSubview:[self btn:MR_KEY_LED_ORANGE t:@"Оранж" bg:[UIColor systemOrangeColor] fg:[UIColor whiteColor]]];
    [c2 addArrangedSubview:[self btn:MR_KEY_LED_CYAN   t:@"Голуб" bg:[UIColor systemCyanColor]   fg:[UIColor blackColor]]];
    [c2 addArrangedSubview:[self btn:MR_KEY_LED_PURPLE t:@"Фиол"  bg:[UIColor systemPurpleColor] fg:[UIColor whiteColor]]];
    [c2 addArrangedSubview:[self btn:MR_KEY_LED_YELLOW t:@"Жёлт"  bg:[UIColor systemYellowColor] fg:[UIColor blackColor]]];
    [root addArrangedSubview:c2];

    UIStackView *fx = [[UIStackView alloc] init];
    fx.distribution = UIStackViewDistributionFillEqually;
    fx.spacing = 10;
    [fx addArrangedSubview:[self btn:MR_KEY_LED_FLASH  t:@"FLASH"  bg:MRCardBg() fg:[UIColor labelColor]]];
    [fx addArrangedSubview:[self btn:MR_KEY_LED_STROBE t:@"STROBE" bg:MRCardBg() fg:[UIColor labelColor]]];
    [fx addArrangedSubview:[self btn:MR_KEY_LED_FADE   t:@"FADE"   bg:MRCardBg() fg:[UIColor labelColor]]];
    [fx addArrangedSubview:[self btn:MR_KEY_LED_SMOOTH t:@"SMOOTH" bg:MRCardBg() fg:[UIColor labelColor]]];
    [root addArrangedSubview:fx];
}

- (UIButton *)btn:(mr_key_t)k t:(NSString *)t bg:(UIColor *)bg fg:(UIColor *)fg {
    UIButton *b = MRMakePillButton(t, @"", bg, fg, 16);
    [b.heightAnchor constraintEqualToConstant:58].active = YES;
    b.tag = (NSInteger)k;
    [b addTarget:self action:@selector(onTap:) forControlEvents:UIControlEventTouchUpInside];
    return b;
}

- (void)onTap:(UIButton *)sender {
    const vayu_ir_code_t *code = mr_preset_lookup_key(_preset, (mr_key_t)sender.tag);
    if (!code) return;
    __weak typeof(self) weakSelf = self;
    [[MRIRDispatcher shared] sendCode:*code completion:^(int rc, size_t bytes, NSString *protoName) {
        typeof(self) s = weakSelf;
        if (!s) return;
        NSString *msg = (rc == 0)
            ? [NSString stringWithFormat:@"RGB команда отправлена (%@ · %zu Б)", protoName, bytes]
            : [NSString stringWithFormat:@"Тест RGB (нет /dev/vayu-ir) · %zu Б", bytes];
        [s->_statusBar flashMessage:msg ok:(rc == 0)];
    }];
}
@end

/* ---- 4. Pronto Hex & Raw NEC Lab VC ---- */

@interface MRProntoViewController : UIViewController
@end

@implementation MRProntoViewController {
    MRStatusBar *_statusBar;
    UITextView *_prontoField;
    UITextField *_hexField;
    UISegmentedControl *_hexProto;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"Pronto Hex / Свой ИК";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIStackView *root = [[UIStackView alloc] init];
    root.translatesAutoresizingMaskIntoConstraints = NO;
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 12;
    [self.view addSubview:root];

    [NSLayoutConstraint activateConstraints:@[
        [root.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:14],
        [root.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:18],
        [root.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-18],
    ]];

    _statusBar = [[MRStatusBar alloc] init];
    [root addArrangedSubview:_statusBar];

    UILabel *l1 = [[UILabel alloc] init];
    l1.text = @"Быстрый 32-битный код (например 20DF10EF или E0E040BF):";
    l1.font = [UIFont systemFontOfSize:13 weight:UIFontWeightMedium];
    l1.textColor = [UIColor secondaryLabelColor];
    l1.numberOfLines = 0;
    [root addArrangedSubview:l1];

    _hexProto = [[UISegmentedControl alloc] initWithItems:@[@"NEC32", @"Samsung32"]];
    _hexProto.selectedSegmentIndex = 0;
    [root addArrangedSubview:_hexProto];

    _hexField = [[UITextField alloc] init];
    _hexField.borderStyle = UITextBorderStyleRoundedRect;
    _hexField.placeholder = @"20DF10EF";
    _hexField.text = @"20DF10EF";
    _hexField.font = [UIFont monospacedSystemFontOfSize:16 weight:UIFontWeightMedium];
    [root addArrangedSubview:_hexField];

    UIButton *sendHex = MRMakePillButton(@"Отправить Hex-код", @"dot.radiowaves.right", MRTealColor(), [UIColor whiteColor], 14);
    [sendHex.heightAnchor constraintEqualToConstant:48].active = YES;
    [sendHex addTarget:self action:@selector(onSendHex) forControlEvents:UIControlEventTouchUpInside];
    [root addArrangedSubview:sendHex];

    UILabel *l2 = [[UILabel alloc] init];
    l2.text = @"Pronto Hex (формат 0000 006D ...):";
    l2.font = [UIFont systemFontOfSize:13 weight:UIFontWeightMedium];
    l2.textColor = [UIColor secondaryLabelColor];
    [root addArrangedSubview:l2];

    _prontoField = [[UITextView alloc] init];
    _prontoField.translatesAutoresizingMaskIntoConstraints = NO;
    _prontoField.font = [UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];
    _prontoField.backgroundColor = MRCardBg();
    _prontoField.layer.cornerRadius = 12;
    _prontoField.text = @"0000 006D 0022 0000 0155 00AA 0015 0015 0015 0015 0015 0040 0015 0015 "
                         "0015 0015 0015 0015 0015 0015 0015 0015 0015 0040 0015 0040 0015 0015 "
                         "0015 0040 0015 0040 0015 0040 0015 0040 0015 0040 0015 0015 0015 0015 "
                         "0015 0015 0015 0040 0015 0015 0015 0015 0015 0015 0015 0015 0015 0040 "
                         "0015 0040 0015 0040 0015 0015 0015 0040 0015 0040 0015 0040 0015 0040 0015 05ED";
    [_prontoField.heightAnchor constraintEqualToConstant:130].active = YES;
    [root addArrangedSubview:_prontoField];

    UIButton *sendPronto = MRMakePillButton(@"Отправить Pronto Hex", @"waveform.path", MRDarkTealColor(), [UIColor whiteColor], 14);
    [sendPronto.heightAnchor constraintEqualToConstant:48].active = YES;
    [sendPronto addTarget:self action:@selector(onSendPronto) forControlEvents:UIControlEventTouchUpInside];
    [root addArrangedSubview:sendPronto];
}

- (void)onSendHex {
    [self.view endEditing:YES];
    unsigned long val = strtoul([_hexField.text UTF8String], NULL, 16);
    vayu_ir_code_t c = {
        _hexProto.selectedSegmentIndex == 0 ? VAYU_IR_PROTO_NEC32 : VAYU_IR_PROTO_SAMSUNG32,
        (uint32_t)val, 0, 0
    };
    __weak typeof(self) weakSelf = self;
    [[MRIRDispatcher shared] sendCode:c completion:^(int rc, size_t bytes, NSString *protoName) {
        typeof(self) s = weakSelf;
        if (!s) return;
        NSString *msg = (rc == 0)
            ? [NSString stringWithFormat:@"OK: %@ 0x%08lX (%zu Б)", protoName, val, bytes]
            : [NSString stringWithFormat:@"Тест %@ 0x%08lX (%zu Б, нет /dev/vayu-ir)", protoName, val, bytes];
        [s->_statusBar flashMessage:msg ok:(rc == 0)];
    }];
}

- (void)onSendPronto {
    [self.view endEditing:YES];
    __weak typeof(self) weakSelf = self;
    [[MRIRDispatcher shared] sendPronto:_prontoField.text completion:^(int rc, size_t bytes, uint32_t hz, size_t pulses) {
        typeof(self) s = weakSelf;
        if (!s) return;
        NSString *msg;
        if (hz == 0) {
            msg = @"Ошибка формата Pronto Hex (нужен 0000 ...)";
        } else if (rc == 0) {
            msg = [NSString stringWithFormat:@"Pronto OK: %u Гц · %zu имп · %zu Б", hz, pulses, bytes];
        } else {
            msg = [NSString stringWithFormat:@"Pronto распарсен (%u Гц · %zu Б, нет /dev/vayu-ir)", hz, bytes];
        }
        [s->_statusBar flashMessage:msg ok:(rc == 0)];
    }];
}
@end

/* ---- 5. Mi Remote Pairing Wizard (Category -> Brand -> Interactive Test) ---- */

@interface MRPairTestViewController : UIViewController
- (instancetype)initWithPresets:(NSArray<NSValue *> *)presets;
@end

@implementation MRPairTestViewController {
    NSArray<NSValue *> *_presets;
    NSUInteger _index;
    MRStatusBar *_statusBar;
    UILabel *_titleLbl;
    UILabel *_subLbl;
    UIButton *_nextBtn;
}

- (instancetype)initWithPresets:(NSArray<NSValue *> *)presets {
    self = [super init];
    if (self) { _presets = presets; _index = 0; }
    return self;
}

- (const mr_preset_t *)currentPreset {
    return (const mr_preset_t *)[_presets[_index] pointerValue];
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"Подбор пульта";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIStackView *root = [[UIStackView alloc] init];
    root.translatesAutoresizingMaskIntoConstraints = NO;
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 18;
    [self.view addSubview:root];

    [NSLayoutConstraint activateConstraints:@[
        [root.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:16],
        [root.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:20],
        [root.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-20],
    ]];

    _statusBar = [[MRStatusBar alloc] init];
    [root addArrangedSubview:_statusBar];

    _titleLbl = [[UILabel alloc] init];
    _titleLbl.font = [UIFont systemFontOfSize:24 weight:UIFontWeightBold];
    _titleLbl.textAlignment = NSTextAlignmentCenter;
    [root addArrangedSubview:_titleLbl];

    _subLbl = [[UILabel alloc] init];
    _subLbl.font = [UIFont systemFontOfSize:14];
    _subLbl.textColor = [UIColor secondaryLabelColor];
    _subLbl.textAlignment = NSTextAlignmentCenter;
    _subLbl.numberOfLines = 0;
    [root addArrangedSubview:_subLbl];

    UIButton *testBtn = MRMakePillButton(@"  Тест (Питание)", @"power", MRTealColor(), [UIColor whiteColor], 48);
    [testBtn.heightAnchor constraintEqualToConstant:96].active = YES;
    testBtn.titleLabel.font = [UIFont systemFontOfSize:22 weight:UIFontWeightBold];
    [testBtn addTarget:self action:@selector(onTest) forControlEvents:UIControlEventTouchUpInside];
    [root addArrangedSubview:testBtn];

    UIStackView *ans = [[UIStackView alloc] init];
    ans.distribution = UIStackViewDistributionFillEqually;
    ans.spacing = 12;

    _nextBtn = MRMakePillButton(@"Нет, следующий", @"arrow.right", MRCardBg(), [UIColor labelColor], 16);
    [_nextBtn.heightAnchor constraintEqualToConstant:52].active = YES;
    [_nextBtn addTarget:self action:@selector(onNext) forControlEvents:UIControlEventTouchUpInside];

    UIButton *saveBtn = MRMakePillButton(@"Да, сохранить!", @"checkmark", MRDarkTealColor(), [UIColor whiteColor], 16);
    [saveBtn.heightAnchor constraintEqualToConstant:52].active = YES;
    [saveBtn addTarget:self action:@selector(onSave) forControlEvents:UIControlEventTouchUpInside];

    [ans addArrangedSubview:_nextBtn];
    [ans addArrangedSubview:saveBtn];
    [root addArrangedSubview:ans];

    [self refreshInfo];
}

- (void)refreshInfo {
    const mr_preset_t *p = [self currentPreset];
    _titleLbl.text = [NSString stringWithFormat:@"%s (%lu / %lu)",
                      p->brand, (unsigned long)(_index + 1), (unsigned long)_presets.count];
    _subLbl.text = [NSString stringWithFormat:@"%s\nНаправьте верхний торец POCO X3 Pro на устройство и нажмите «Тест».", p->variant];
    _nextBtn.enabled = (_presets.count > 1);
    _nextBtn.alpha = (_presets.count > 1) ? 1.0 : 0.4;
}

- (void)onTest {
    const mr_preset_t *p = [self currentPreset];
    __weak typeof(self) weakSelf = self;
    if (p->is_ac) {
        vayu_ac_state_t st = { p->ac_brand, true, VAYU_AC_MODE_COOL, VAYU_AC_FAN_AUTO, 23, false, false, false };
        [[MRIRDispatcher shared] sendAC:st completion:^(int rc, size_t bytes) {
            typeof(self) s = weakSelf;
            if (!s) return;
            [s->_statusBar flashMessage:rc == 0
                ? [NSString stringWithFormat:@"Отправлен тест AC (%zu Б)", bytes]
                : [NSString stringWithFormat:@"Демо AC (%zu Б, нет /dev/vayu-ir)", bytes] ok:(rc == 0)];
        }];
    } else {
        const vayu_ir_code_t *code = mr_preset_lookup_key(p, MR_KEY_POWER);
        if (!code && p->key_count > 0) code = &p->keys[0].code;
        if (code) {
            [[MRIRDispatcher shared] sendCode:*code completion:^(int rc, size_t bytes, NSString *protoName) {
                typeof(self) s = weakSelf;
                if (!s) return;
                [s->_statusBar flashMessage:rc == 0
                    ? [NSString stringWithFormat:@"Отправлено (%@ · %zu Б)", protoName, bytes]
                    : [NSString stringWithFormat:@"Демо (%@ · %zu Б)", protoName, bytes] ok:(rc == 0)];
            }];
        }
    }
}

- (void)onNext {
    _index = (_index + 1) % _presets.count;
    [self refreshInfo];
}

- (void)onSave {
    const mr_preset_t *p = [self currentPreset];
    [MRSavedStore addPreset:p customName:nil];
    [self.navigationController popToRootViewControllerAnimated:YES];
}
@end

@interface MRBrandListViewController : UITableViewController
- (instancetype)initWithCategory:(mr_category_t)cat;
@end

@implementation MRBrandListViewController {
    mr_category_t _cat;
    NSMutableArray<NSString *> *_brands;
    NSMutableDictionary<NSString *, NSMutableArray<NSValue *> *> *_byBrand;
}

- (instancetype)initWithCategory:(mr_category_t)cat {
    self = [super initWithStyle:UITableViewStyleInsetGrouped];
    if (self) { _cat = cat; }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = [NSString stringWithUTF8String:mr_category_name_ru(_cat)];
    _brands = [NSMutableArray array];
    _byBrand = [NSMutableDictionary dictionary];
    for (size_t i = 0; i < mr_preset_count(); i++) {
        const mr_preset_t *p = mr_preset_at(i);
        if (p->category != _cat) continue;
        NSString *b = [NSString stringWithUTF8String:p->brand];
        if (!_byBrand[b]) {
            [_brands addObject:b];
            _byBrand[b] = [NSMutableArray array];
        }
        [_byBrand[b] addObject:[NSValue valueWithPointer:p]];
    }
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)sec {
    (void)tv; (void)sec;
    return (NSInteger)_brands.count;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip {
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"b"];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"b"];
    NSString *b = _brands[(NSUInteger)ip.row];
    NSArray *variants = _byBrand[b];
    const mr_preset_t *first = (const mr_preset_t *)[variants[0] pointerValue];
    cell.textLabel.text = b;
    cell.textLabel.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    cell.detailTextLabel.text = variants.count > 1
        ? [NSString stringWithFormat:@"%lu вариантов · %s", (unsigned long)variants.count, first->variant]
        : [NSString stringWithUTF8String:first->variant];
    cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip {
    [tv deselectRowAtIndexPath:ip animated:YES];
    NSString *b = _brands[(NSUInteger)ip.row];
    MRPairTestViewController *vc = [[MRPairTestViewController alloc] initWithPresets:_byBrand[b]];
    [self.navigationController pushViewController:vc animated:YES];
}
@end

@interface MRCategoryViewController : UIViewController
@end

@implementation MRCategoryViewController
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"Добавить пульт";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIScrollView *scroll = [[UIScrollView alloc] init];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:scroll];

    UIStackView *root = [[UIStackView alloc] init];
    root.translatesAutoresizingMaskIntoConstraints = NO;
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 12;
    [scroll addSubview:root];

    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
        [root.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:16],
        [root.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor constant:16],
        [root.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor constant:-16],
        [root.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-24],
    ]];

    for (int i = 0; i < MR_CAT_COUNT; i += 2) {
        UIStackView *row = [[UIStackView alloc] init];
        row.axis = UILayoutConstraintAxisHorizontal;
        row.distribution = UIStackViewDistributionFillEqually;
        row.spacing = 12;
        for (int j = 0; j < 2 && (i + j) < MR_CAT_COUNT; j++) {
            mr_category_t cat = (mr_category_t)(i + j);
            NSString *name = [NSString stringWithFormat:@" %@", [NSString stringWithUTF8String:mr_category_name_ru(cat)]];
            NSString *sym = [NSString stringWithUTF8String:mr_category_symbol(cat)];
            UIButton *card = MRMakePillButton(name, sym, MRCardBg(), MRTealColor(), 18);
            [card setTitleColor:[UIColor labelColor] forState:UIControlStateNormal];
            [card.heightAnchor constraintEqualToConstant:82].active = YES;
            card.tag = (NSInteger)cat;
            [card addTarget:self action:@selector(onCategory:) forControlEvents:UIControlEventTouchUpInside];
            [row addArrangedSubview:card];
        }
        [root addArrangedSubview:row];
    }
}

- (void)onCategory:(UIButton *)sender {
    MRBrandListViewController *vc = [[MRBrandListViewController alloc] initWithCategory:(mr_category_t)sender.tag];
    [self.navigationController pushViewController:vc animated:YES];
}
@end

/* ---- 6. Home Screen VC ---- */

@interface MRHomeViewController : UIViewController <UITableViewDataSource, UITableViewDelegate>
@end

@implementation MRHomeViewController {
    MRStatusBar *_statusBar;
    UITableView *_table;
    NSMutableArray<NSDictionary *> *_saved;
    NSMutableArray<NSDictionary *> *_customs;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"Mi Пульт";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];
    self.navigationController.navigationBar.prefersLargeTitles = YES;

    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc]
        initWithTitle:@"Онлайн" style:UIBarButtonItemStylePlain target:self action:@selector(openOnline)];
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc]
        initWithBarButtonSystemItem:UIBarButtonSystemItemAdd target:self action:@selector(openAddMenu)];

    _statusBar = [[MRStatusBar alloc] init];
    [self.view addSubview:_statusBar];

    UIStackView *quickRow = [[UIStackView alloc] init];
    quickRow.translatesAutoresizingMaskIntoConstraints = NO;
    quickRow.axis = UILayoutConstraintAxisHorizontal;
    quickRow.distribution = UIStackViewDistributionFillEqually;
    quickRow.spacing = 10;

    UIButton *ledTestBtn = MRMakePillButton(@" Тест ИК", @"light.beacon.max.fill",
                                            MRTealColor(), [UIColor whiteColor], 14);
    [ledTestBtn addTarget:self action:@selector(onLedTest) forControlEvents:UIControlEventTouchUpInside];

    UIButton *onlineBtn = MRMakePillButton(@" 9000+ Онлайн", @"globe",
                                           MRDarkTealColor(), [UIColor whiteColor], 14);
    [onlineBtn addTarget:self action:@selector(openOnline) forControlEvents:UIControlEventTouchUpInside];

    UIButton *customBtn = MRMakePillButton(@" Свой пульт", @"slider.horizontal.3",
                                           MRCardBg(), MRTealColor(), 14);
    [customBtn setTitleColor:[UIColor labelColor] forState:UIControlStateNormal];
    [customBtn addTarget:self action:@selector(createCustomRemote) forControlEvents:UIControlEventTouchUpInside];

    [quickRow addArrangedSubview:ledTestBtn];
    [quickRow addArrangedSubview:onlineBtn];
    [quickRow addArrangedSubview:customBtn];
    [self.view addSubview:quickRow];

    _table = [[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStyleInsetGrouped];
    _table.translatesAutoresizingMaskIntoConstraints = NO;
    _table.dataSource = self;
    _table.delegate = self;
    [self.view addSubview:_table];

    [NSLayoutConstraint activateConstraints:@[
        [_statusBar.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:8],
        [_statusBar.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:16],
        [_statusBar.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-16],

        [quickRow.topAnchor constraintEqualToAnchor:_statusBar.bottomAnchor constant:10],
        [quickRow.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:16],
        [quickRow.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-16],
        [quickRow.heightAnchor constraintEqualToConstant:44],

        [_table.topAnchor constraintEqualToAnchor:quickRow.bottomAnchor constant:6],
        [_table.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [_table.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
        [_table.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
    ]];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    _saved = [MRSavedStore loadRemotes];
    _customs = [MRCustomStore loadCustomRemotes];
    [_statusBar refreshIdle];
    [_table reloadData];
}

- (void)openOnline {
    [self.navigationController pushViewController:[[MROnlineCatalogViewController alloc] init] animated:YES];
}

- (void)openAddWizard {
    [self.navigationController pushViewController:[[MRCategoryViewController alloc] init] animated:YES];
}

- (void)openPronto {
    [self.navigationController pushViewController:[[MRProntoViewController alloc] init] animated:YES];
}

- (void)createCustomRemote {
    UIAlertController *a = [UIAlertController alertControllerWithTitle:@"Новый свой пульт"
                                                               message:@"Введите название (кнопки NEC / Samsung / Sony / RC6 / Pronto / Raw добавите внутри):"
                                                        preferredStyle:UIAlertControllerStyleAlert];
    [a addTextFieldWithConfigurationHandler:^(UITextField *tf) { tf.placeholder = @"Например: Телевизор в зале"; }];
    [a addAction:[UIAlertAction actionWithTitle:@"Создать" style:UIAlertActionStyleDefault handler:^(UIAlertAction *act) {
        (void)act;
        NSString *name = a.textFields.firstObject.text.length > 0 ? a.textFields.firstObject.text : @"Мой пульт";
        NSDictionary *rem = @{
            @"id": [NSString stringWithFormat:@"custom_%@", [[NSUUID UUID] UUIDString]],
            @"name": name,
            @"source": @"Кастомный пульт",
            @"buttons": @[],
        };
        [MRCustomStore upsertCustomRemote:rem];
        MRCustomRemoteViewController *vc = [[MRCustomRemoteViewController alloc] initWithRemote:rem previewMode:NO];
        [self.navigationController pushViewController:vc animated:YES];
    }]];
    [a addAction:[UIAlertAction actionWithTitle:@"Отмена" style:UIAlertActionStyleCancel handler:nil]];
    [self presentViewController:a animated:YES completion:nil];
}

- (void)importClipboardIR {
    NSString *clip = [UIPasteboard generalPasteboard].string;
    NSArray *btns = [MRCustomStore buttonsFromFlipperIRText:clip];
    if (btns.count == 0) {
        [_statusBar flashMessage:@"В буфере нет Flipper .ir текста (Filetype: IR signals file)" ok:NO];
        return;
    }
    NSDictionary *rem = @{
        @"id": [NSString stringWithFormat:@"custom_%@", [[NSUUID UUID] UUIDString]],
        @"name": [NSString stringWithFormat:@"Импорт .ir (%lu кн.)", (unsigned long)btns.count],
        @"source": @"Буфер обмена (.ir)",
        @"buttons": btns,
    };
    [MRCustomStore upsertCustomRemote:rem];
    MRCustomRemoteViewController *vc = [[MRCustomRemoteViewController alloc] initWithRemote:rem previewMode:NO];
    [self.navigationController pushViewController:vc animated:YES];
}

- (void)openAddMenu {
    UIAlertController *ac = [UIAlertController alertControllerWithTitle:@"Добавить пульт" message:nil preferredStyle:UIAlertControllerStyleActionSheet];
    [ac addAction:[UIAlertAction actionWithTitle:@"Офлайн-база (33 пульта · 8 категорий)" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { (void)a; [self openAddWizard]; }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Онлайн-каталог Flipper-IRDB (9 000+ пультов)" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { (void)a; [self openOnline]; }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Создать свой кастомный пульт" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { (void)a; [self createCustomRemote]; }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Импорт .ir (Flipper Zero) из буфера" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { (void)a; [self importClipboardIR]; }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Лаборатория Pronto Hex / NEC32" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { (void)a; [self openPronto]; }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Отмена" style:UIAlertActionStyleCancel handler:nil]];
    [self presentViewController:ac animated:YES completion:nil];
}

- (void)onLedTest {
    vayu_ir_code_t burst = { VAYU_IR_PROTO_RAW_BURST, 38000u, 250u, 0 };
    __weak typeof(self) weakSelf = self;
    [[MRIRDispatcher shared] sendCode:burst completion:^(int rc, size_t bytes, NSString *protoName) {
        (void)protoName;
        typeof(self) s = weakSelf;
        if (!s) return;
        NSString *msg = (rc == 0)
            ? [NSString stringWithFormat:@"ИК-диод мигнул 38 кГц · 250 мс (%zu Б)!", bytes]
            : [NSString stringWithFormat:@"Нет /dev/vayu-ir (нужен vayu_ir=1) · %zu Б", bytes];
        [s->_statusBar flashMessage:msg ok:(rc == 0)];
    }];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv {
    (void)tv;
    return _customs.count > 0 ? 2 : 1;
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)sec {
    (void)tv;
    if (_customs.count > 0 && sec == 0) return (NSInteger)_customs.count;
    return (NSInteger)_saved.count;
}

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)sec {
    (void)tv;
    if (_customs.count > 0 && sec == 0) {
        return [NSString stringWithFormat:@"Кастомные и онлайн-пульты (%lu)", (unsigned long)_customs.count];
    }
    return [NSString stringWithFormat:@"Встроенные пульты (в базе %zu · онлайн 9000+)", mr_preset_count()];
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip {
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"r"];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"r"];
    if (_customs.count > 0 && ip.section == 0) {
        NSDictionary *rem = _customs[(NSUInteger)ip.row];
        NSArray *btns = rem[@"buttons"];
        cell.textLabel.text = rem[@"name"] ?: @"Свой пульт";
        cell.textLabel.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
        cell.detailTextLabel.text = [NSString stringWithFormat:@"%lu кн. · %@", (unsigned long)btns.count, rem[@"source"] ?: @"Кастом"];
        cell.imageView.image = [UIImage systemImageNamed:@"slider.horizontal.3"];
        cell.imageView.tintColor = MRDarkTealColor();
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        return cell;
    }
    NSDictionary *item = _saved[(NSUInteger)ip.row];
    const mr_preset_t *p = mr_preset_find_by_id([item[@"id"] UTF8String]);
    cell.textLabel.text = item[@"name"];
    cell.textLabel.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    if (p) {
        cell.detailTextLabel.text = [NSString stringWithFormat:@"%s · %s", p->brand, p->variant];
        cell.imageView.image = [UIImage systemImageNamed:[NSString stringWithUTF8String:mr_category_symbol(p->category)]];
        cell.imageView.tintColor = MRTealColor();
    }
    cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip {
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (_customs.count > 0 && ip.section == 0) {
        NSDictionary *rem = _customs[(NSUInteger)ip.row];
        MRCustomRemoteViewController *vc = [[MRCustomRemoteViewController alloc] initWithRemote:rem previewMode:NO];
        [self.navigationController pushViewController:vc animated:YES];
        return;
    }
    NSDictionary *item = _saved[(NSUInteger)ip.row];
    const mr_preset_t *p = mr_preset_find_by_id([item[@"id"] UTF8String]);
    if (!p) return;
    UIViewController *vc;
    if (p->is_ac) {
        vc = [[MRACViewController alloc] initWithPreset:p title:item[@"name"]];
    } else if (p->category == MR_CAT_LED) {
        vc = [[MRLEDViewController alloc] initWithPreset:p title:item[@"name"]];
    } else {
        vc = [[MRRemoteViewController alloc] initWithPreset:p title:item[@"name"]];
    }
    [self.navigationController pushViewController:vc animated:YES];
}

- (BOOL)tableView:(UITableView *)tv canEditRowAtIndexPath:(NSIndexPath *)ip {
    (void)tv; (void)ip;
    return YES;
}

- (void)tableView:(UITableView *)tv commitEditingStyle:(UITableViewCellEditingStyle)style forRowAtIndexPath:(NSIndexPath *)ip {
    if (style == UITableViewCellEditingStyleDelete) {
        if (_customs.count > 0 && ip.section == 0) {
            NSDictionary *rem = _customs[(NSUInteger)ip.row];
            [MRCustomStore deleteCustomRemoteById:rem[@"id"]];
            [_customs removeObjectAtIndex:(NSUInteger)ip.row];
            [tv reloadData];
        } else {
            [_saved removeObjectAtIndex:(NSUInteger)ip.row];
            [MRSavedStore saveRemotes:_saved];
            [tv deleteRowsAtIndexPaths:@[ip] withRowAnimation:UITableViewRowAnimationAutomatic];
        }
    }
}
@end

/* ---- App Delegate & main() ---- */

@interface MRAppDelegate : UIResponder <UIApplicationDelegate>
@property (nonatomic, strong) UIWindow *window;
@end

@implementation MRAppDelegate
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)opts {
    (void)application; (void)opts;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CGRect bounds = [UIScreen mainScreen].bounds;
#pragma clang diagnostic pop
    self.window = [[UIWindow alloc] initWithFrame:bounds];
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:[[MRHomeViewController alloc] init]];
    nav.navigationBar.tintColor = MRTealColor();
    self.window.rootViewController = nav;
    [self.window makeKeyAndVisible];
    return YES;
}
@end

int main(int argc, char *argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([MRAppDelegate class]));
    }
}
