/*
 * MiRemoteOnlineCustom.m — Online Flipper-IRDB (9,001+ remotes) & Custom Remote Builder
 * for Mi Пульт (MiRemote.app).
 */
#import "MiRemoteOnlineCustom.h"
#include "vayu_ir_proto.h"

/* Forward declarations from MiRemoteApp.m */
@interface MRIRDispatcher : NSObject
+ (instancetype)shared;
- (BOOL)hwAvailable;
- (void)sendCode:(vayu_ir_code_t)code completion:(void (^)(int rc, size_t bytes, NSString *protoName))completion;
- (void)sendPronto:(NSString *)hex completion:(void (^)(int rc, size_t bytes, uint32_t carrierHz, size_t pulses))completion;
- (void)sendRawUS:(NSString *)usText freq:(uint32_t)freq completion:(void (^)(int rc, size_t bytes))completion;
@end

@interface MRStatusBar : UIView
- (void)flashMessage:(NSString *)msg ok:(BOOL)ok;
- (void)refreshIdle;
@end

static UIColor *MROCTeal(void)     { return [UIColor colorWithRed:0.00 green:0.75 blue:0.65 alpha:1.0]; }
static UIColor *MROCDarkTeal(void) { return [UIColor colorWithRed:0.00 green:0.54 blue:0.48 alpha:1.0]; }
static UIColor *MROCCardBg(void)   { return [UIColor secondarySystemGroupedBackgroundColor]; }

static NSString *const kCustomRemotesKey = @"miremote_custom_remotes_v1";
static NSString *const kFlipperTreeURL   = @"https://api.github.com/repos/Lucaslhm/Flipper-IRDB/git/trees/main?recursive=1";
static NSString *const kFlipperRawPrefix = @"https://raw.githubusercontent.com/Lucaslhm/Flipper-IRDB/main/";

/* ---- Persistent Store for Custom & Downloaded Online Remotes ---- */

@implementation MRCustomStore

+ (NSMutableArray<NSDictionary *> *)loadCustomRemotes {
    NSArray *raw = [[NSUserDefaults standardUserDefaults] arrayForKey:kCustomRemotesKey];
    return raw ? [raw mutableCopy] : [NSMutableArray array];
}

+ (void)saveCustomRemotes:(NSArray<NSDictionary *> *)remotes {
    [[NSUserDefaults standardUserDefaults] setObject:remotes forKey:kCustomRemotesKey];
    [[NSUserDefaults standardUserDefaults] synchronize];
}

+ (NSDictionary *)findCustomById:(NSString *)rid {
    if (rid.length == 0) return nil;
    for (NSDictionary *r in [self loadCustomRemotes]) {
        if ([r[@"id"] isEqualToString:rid]) return r;
    }
    return nil;
}

+ (void)upsertCustomRemote:(NSDictionary *)remote {
    if (!remote[@"id"]) return;
    NSMutableArray *arr = [self loadCustomRemotes];
    NSInteger idx = NSNotFound;
    for (NSUInteger i = 0; i < arr.count; i++) {
        if ([arr[i][@"id"] isEqualToString:remote[@"id"]]) {
            idx = (NSInteger)i;
            break;
        }
    }
    if (idx != NSNotFound) {
        arr[(NSUInteger)idx] = remote;
    } else {
        [arr insertObject:remote atIndex:0];
    }
    [self saveCustomRemotes:arr];
}

+ (void)deleteCustomRemoteById:(NSString *)rid {
    if (rid.length == 0) return;
    NSMutableArray *arr = [self loadCustomRemotes];
    for (NSInteger i = (NSInteger)arr.count - 1; i >= 0; i--) {
        if ([arr[(NSUInteger)i][@"id"] isEqualToString:rid]) {
            [arr removeObjectAtIndex:(NSUInteger)i];
        }
    }
    [self saveCustomRemotes:arr];
}

+ (NSArray<NSDictionary *> *)buttonsFromFlipperIRText:(NSString *)text {
    if (text.length == 0) return @[];
    const size_t kMaxSigs = 128;
    vayu_ir_flipper_sig_t *sigs = (vayu_ir_flipper_sig_t *)calloc(kMaxSigs, sizeof(*sigs));
    if (!sigs) return @[];
    int n = vayu_ir_parse_flipper_ir([text UTF8String], sigs, kMaxSigs);
    NSMutableArray<NSDictionary *> *out = [NSMutableArray array];
    for (int i = 0; i < n; i++) {
        NSString *name = [NSString stringWithUTF8String:sigs[i].name] ?: @"Btn";
        if (sigs[i].is_raw) {
            NSMutableString *us = [NSMutableString stringWithCapacity:sigs[i].raw.count * 5];
            for (size_t k = 0; k < sigs[i].raw.count; k++) {
                if (k > 0) [us appendString:@" "];
                [us appendFormat:@"%u", sigs[i].raw.durations_us[k]];
            }
            [out addObject:@{
                @"name": name,
                @"kind": @"raw",
                @"freq": @(sigs[i].raw.carrier_hz),
                @"raw_us": us,
            }];
        } else {
            [out addObject:@{
                @"name": name,
                @"kind": @"code",
                @"proto": @((int)sigs[i].code.proto),
                @"addr": @(sigs[i].code.addr),
                @"cmd": @(sigs[i].code.cmd),
                @"extra": @(sigs[i].code.extra),
            }];
        }
    }
    free(sigs);
    return out;
}

+ (NSString *)exportFlipperIRText:(NSDictionary *)remote {
    NSMutableString *s = [NSMutableString stringWithString:@"Filetype: IR signals file\nVersion: 1\n"];
    NSString *title = remote[@"name"] ?: @"Custom";
    [s appendFormat:@"# Exported from MiRemote iOS (HakiOS vayu): %@\n", title];
    NSArray<NSDictionary *> *btns = remote[@"buttons"];
    for (NSDictionary *b in btns) {
        NSString *name = [b[@"name"] stringByReplacingOccurrencesOfString:@"\n" withString:@" "] ?: @"Btn";
        NSString *kind = b[@"kind"] ?: @"code";
        [s appendString:@"#\n"];
        [s appendFormat:@"name: %@\n", name];
        if ([kind isEqualToString:@"raw"]) {
            uint32_t hz = [b[@"freq"] unsignedIntValue] ?: 38000u;
            [s appendFormat:@"type: raw\nfrequency: %u\nduty_cycle: 0.330000\ndata: %@\n", hz, b[@"raw_us"] ?: @""];
        } else if ([kind isEqualToString:@"pronto"]) {
            vayu_ir_pulses_t p;
            if (vayu_ir_parse_pronto([b[@"pronto"] UTF8String] ?: "", &p) == 0) {
                NSMutableString *us = [NSMutableString string];
                for (size_t k = 0; k < p.count; k++) {
                    if (k > 0) [us appendString:@" "];
                    [us appendFormat:@"%u", p.durations_us[k]];
                }
                [s appendFormat:@"type: raw\nfrequency: %u\nduty_cycle: 0.330000\ndata: %@\n", p.carrier_hz, us];
            }
        } else {
            vayu_ir_proto_t pr = (vayu_ir_proto_t)[b[@"proto"] intValue];
            uint32_t addr = [b[@"addr"] unsignedIntValue];
            uint32_t cmd  = [b[@"cmd"] unsignedIntValue];
            if (pr == VAYU_IR_PROTO_NEC) {
                [s appendFormat:@"type: parsed\nprotocol: NEC\naddress: %02X 00 00 00\ncommand: %02X 00 00 00\n",
                 addr & 0xffu, cmd & 0xffu];
            } else if (pr == VAYU_IR_PROTO_NECX) {
                [s appendFormat:@"type: parsed\nprotocol: NECext\naddress: %02X %02X 00 00\ncommand: %02X 00 00 00\n",
                 addr & 0xffu, (addr >> 8) & 0xffu, cmd & 0xffu];
            } else if (pr == VAYU_IR_PROTO_SONY12) {
                [s appendFormat:@"type: parsed\nprotocol: SIRC\naddress: %02X 00 00 00\ncommand: %02X 00 00 00\n",
                 addr & 0x1fu, cmd & 0x7fu];
            } else if (pr == VAYU_IR_PROTO_RC5) {
                [s appendFormat:@"type: parsed\nprotocol: RC5\naddress: %02X 00 00 00\ncommand: %02X 00 00 00\n",
                 addr & 0x1fu, cmd & 0x7fu];
            } else if (pr == VAYU_IR_PROTO_RC6) {
                [s appendFormat:@"type: parsed\nprotocol: RC6\naddress: %02X 00 00 00\ncommand: %02X 00 00 00\n",
                 addr & 0xffu, cmd & 0xffu];
            } else {
                /* Encode any other protocol (NEC32, Samsung32, etc.) as universal raw timings */
                vayu_ir_code_t c = { pr, addr, cmd, [b[@"extra"] unsignedIntValue] };
                vayu_ir_pulses_t p;
                if (vayu_ir_encode_code(&c, 0, &p) == 0) {
                    NSMutableString *us = [NSMutableString string];
                    for (size_t k = 0; k < p.count; k++) {
                        if (k > 0) [us appendString:@" "];
                        [us appendFormat:@"%u", p.durations_us[k]];
                    }
                    [s appendFormat:@"type: raw\nfrequency: %u\nduty_cycle: 0.330000\ndata: %@\n", p.carrier_hz, us];
                }
            }
        }
    }
    return s;
}
@end

/* ---- Add Custom Button Sheet VC ---- */

@interface MRAddButtonViewController : UIViewController
@property (nonatomic, copy) void (^onSave)(NSDictionary *buttonDict);
@end

@implementation MRAddButtonViewController {
    UITextField *_nameField;
    UISegmentedControl *_protoSeg;
    UITextField *_addrField;
    UITextField *_cmdField;
    UITextView *_rawField;
    UILabel *_hintLabel;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"Новая кнопка";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc]
        initWithTitle:@"Отмена" style:UIBarButtonItemStylePlain target:self action:@selector(onCancel)];
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc]
        initWithTitle:@"Добавить" style:UIBarButtonItemStyleDone target:self action:@selector(onAdd)];

    UIStackView *root = [[UIStackView alloc] init];
    root.translatesAutoresizingMaskIntoConstraints = NO;
    root.axis = UILayoutConstraintAxisVertical;
    root.spacing = 12;
    [self.view addSubview:root];

    [NSLayoutConstraint activateConstraints:@[
        [root.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:16],
        [root.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:18],
        [root.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-18],
    ]];

    _nameField = [[UITextField alloc] init];
    _nameField.borderStyle = UITextBorderStyleRoundedRect;
    _nameField.placeholder = @"Название кнопки (напр. Питание, Свет, Вход)";
    [root addArrangedSubview:_nameField];

    _protoSeg = [[UISegmentedControl alloc] initWithItems:@[@"NEC32", @"Samsung", @"NEC", @"Sony", @"RC6", @"Pronto", @"Raw"]];
    _protoSeg.selectedSegmentIndex = 0;
    [_protoSeg addTarget:self action:@selector(onProtoChanged) forControlEvents:UIControlEventValueChanged];
    [root addArrangedSubview:_protoSeg];

    _hintLabel = [[UILabel alloc] init];
    _hintLabel.font = [UIFont systemFontOfSize:13];
    _hintLabel.textColor = [UIColor secondaryLabelColor];
    _hintLabel.numberOfLines = 0;
    [root addArrangedSubview:_hintLabel];

    _addrField = [[UITextField alloc] init];
    _addrField.borderStyle = UITextBorderStyleRoundedRect;
    _addrField.font = [UIFont monospacedSystemFontOfSize:15 weight:UIFontWeightMedium];
    _addrField.autocapitalizationType = UITextAutocapitalizationTypeAllCharacters;
    [root addArrangedSubview:_addrField];

    _cmdField = [[UITextField alloc] init];
    _cmdField.borderStyle = UITextBorderStyleRoundedRect;
    _cmdField.font = [UIFont monospacedSystemFontOfSize:15 weight:UIFontWeightMedium];
    _cmdField.autocapitalizationType = UITextAutocapitalizationTypeAllCharacters;
    [root addArrangedSubview:_cmdField];

    _rawField = [[UITextView alloc] init];
    _rawField.translatesAutoresizingMaskIntoConstraints = NO;
    _rawField.font = [UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];
    _rawField.backgroundColor = MROCCardBg();
    _rawField.layer.cornerRadius = 10;
    [_rawField.heightAnchor constraintEqualToConstant:110].active = YES;
    [root addArrangedSubview:_rawField];

    UIButton *testBtn = [UIButton buttonWithType:UIButtonTypeSystem];
    testBtn.backgroundColor = MROCTeal();
    [testBtn setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    [testBtn setTitle:@"Проверить сигнал сейчас" forState:UIControlStateNormal];
    testBtn.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
    testBtn.layer.cornerRadius = 14;
    [testBtn.heightAnchor constraintEqualToConstant:48].active = YES;
    [testBtn addTarget:self action:@selector(onTestNow) forControlEvents:UIControlEventTouchUpInside];
    [root addArrangedSubview:testBtn];

    [self onProtoChanged];
}

- (void)onProtoChanged {
    NSInteger s = _protoSeg.selectedSegmentIndex;
    BOOL needCmd = (s == 2 || s == 3 || s == 4);
    BOOL needRaw = (s == 5 || s == 6);
    _addrField.hidden = (s == 5);
    _cmdField.hidden = !needCmd;
    _rawField.hidden = !needRaw;

    if (s == 0) {
        _hintLabel.text = @"32-битный NEC hex (напр. 20DF10EF — LG Power):";
        _addrField.placeholder = @"20DF10EF";
    } else if (s == 1) {
        _hintLabel.text = @"32-битный Samsung hex (напр. E0E040BF — Samsung Power):";
        _addrField.placeholder = @"E0E040BF";
    } else if (s == 2) {
        _hintLabel.text = @"NEC адрес (hex, напр. 04) и команда (hex, напр. 08):";
        _addrField.placeholder = @"Адрес hex (04)";
        _cmdField.placeholder  = @"Команда hex (08)";
    } else if (s == 3) {
        _hintLabel.text = @"Sony SIRC-12: адрес (hex, напр. 01) и команда (hex, напр. 15):";
        _addrField.placeholder = @"Адрес hex (01)";
        _cmdField.placeholder  = @"Команда hex (15)";
    } else if (s == 4) {
        _hintLabel.text = @"Philips RC6: адрес (hex, 00) и команда (hex, 0C):";
        _addrField.placeholder = @"Адрес hex (00)";
        _cmdField.placeholder  = @"Команда hex (0C)";
    } else if (s == 5) {
        _hintLabel.text = @"Вставьте строку Pronto Hex (начинается с 0000 ...):";
    } else {
        _hintLabel.text = @"Частота в Гц (по умолч. 38000) и длительности импульсов в мкс через пробел:";
        _addrField.placeholder = @"38000";
    }
}

- (NSDictionary *)buildDict {
    NSString *name = _nameField.text.length > 0 ? _nameField.text : @"Кнопка";
    NSInteger s = _protoSeg.selectedSegmentIndex;
    if (s == 5) {
        return @{ @"name": name, @"kind": @"pronto", @"pronto": _rawField.text ?: @"" };
    }
    if (s == 6) {
        uint32_t hz = (uint32_t)strtoul([_addrField.text UTF8String] ?: "38000", NULL, 10);
        if (hz < 10000u || hz > 100000u) hz = 38000u;
        return @{ @"name": name, @"kind": @"raw", @"freq": @(hz), @"raw_us": _rawField.text ?: @"" };
    }
    vayu_ir_proto_t pr = VAYU_IR_PROTO_NEC32;
    if (s == 1) pr = VAYU_IR_PROTO_SAMSUNG32;
    else if (s == 2) pr = VAYU_IR_PROTO_NEC;
    else if (s == 3) pr = VAYU_IR_PROTO_SONY12;
    else if (s == 4) pr = VAYU_IR_PROTO_RC6;
    uint32_t addr = (uint32_t)strtoul([_addrField.text UTF8String] ?: "0", NULL, 16);
    uint32_t cmd  = (uint32_t)strtoul([_cmdField.text UTF8String] ?: "0", NULL, 16);
    return @{ @"name": name, @"kind": @"code", @"proto": @((int)pr), @"addr": @(addr), @"cmd": @(cmd), @"extra": @(0) };
}

- (void)onTestNow {
    [self.view endEditing:YES];
    NSDictionary *d = [self buildDict];
    NSString *kind = d[@"kind"];
    if ([kind isEqualToString:@"pronto"]) {
        [[MRIRDispatcher shared] sendPronto:d[@"pronto"] completion:nil];
    } else if ([kind isEqualToString:@"raw"]) {
        [[MRIRDispatcher shared] sendRawUS:d[@"raw_us"] freq:[d[@"freq"] unsignedIntValue] completion:nil];
    } else {
        vayu_ir_code_t c = { (vayu_ir_proto_t)[d[@"proto"] intValue],
                             [d[@"addr"] unsignedIntValue], [d[@"cmd"] unsignedIntValue], 0 };
        [[MRIRDispatcher shared] sendCode:c completion:nil];
    }
}

- (void)onCancel { [self dismissViewControllerAnimated:YES completion:nil]; }

- (void)onAdd {
    NSDictionary *d = [self buildDict];
    if (self.onSave) self.onSave(d);
    [self dismissViewControllerAnimated:YES completion:nil];
}
@end

/* ---- Custom & Downloaded Flipper-IRDB Remote Controller ---- */

@implementation MRCustomRemoteViewController {
    NSMutableDictionary *_remote;
    NSMutableArray<NSDictionary *> *_buttons;
    BOOL _previewMode;
    BOOL _editMode;
    MRStatusBar *_statusBar;
    UIStackView *_gridStack;
    UIButton *_saveBanner;
}

- (instancetype)initWithRemote:(NSDictionary *)remote previewMode:(BOOL)preview {
    self = [super init];
    if (self) {
        _remote = [remote mutableCopy];
        _buttons = [NSMutableArray arrayWithArray:(remote[@"buttons"] ?: @[])];
        _previewMode = preview;
        _editMode = NO;
    }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = _remote[@"name"] ?: @"Свой пульт";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIBarButtonItem *addBtn = [[UIBarButtonItem alloc]
        initWithBarButtonSystemItem:UIBarButtonSystemItemAdd target:self action:@selector(onAddButton)];
    UIBarButtonItem *moreBtn = [[UIBarButtonItem alloc]
        initWithTitle:@"Опции" style:UIBarButtonItemStylePlain target:self action:@selector(onOptions)];
    self.navigationItem.rightBarButtonItems = @[addBtn, moreBtn];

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
        [root.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:12],
        [root.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor constant:16],
        [root.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor constant:-16],
        [root.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-28],
    ]];

    _statusBar = [[MRStatusBar alloc] init];
    [root addArrangedSubview:_statusBar];

    if (_remote[@"source"]) {
        UILabel *src = [[UILabel alloc] init];
        src.font = [UIFont systemFontOfSize:12 weight:UIFontWeightMedium];
        src.textColor = [UIColor secondaryLabelColor];
        src.text = [NSString stringWithFormat:@"Источник: %@ · Кнопок: %lu", _remote[@"source"], (unsigned long)_buttons.count];
        src.numberOfLines = 2;
        [root addArrangedSubview:src];
    }

    if (_previewMode) {
        _saveBanner = [UIButton buttonWithType:UIButtonTypeSystem];
        _saveBanner.backgroundColor = MROCDarkTeal();
        [_saveBanner setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
        [_saveBanner setTitle:@"Сохранить этот пульт в «Мои пульты»" forState:UIControlStateNormal];
        _saveBanner.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightBold];
        _saveBanner.layer.cornerRadius = 14;
        [_saveBanner.heightAnchor constraintEqualToConstant:48].active = YES;
        [_saveBanner addTarget:self action:@selector(onSavePreview) forControlEvents:UIControlEventTouchUpInside];
        [root addArrangedSubview:_saveBanner];
    }

    _gridStack = [[UIStackView alloc] init];
    _gridStack.axis = UILayoutConstraintAxisVertical;
    _gridStack.spacing = 10;
    [root addArrangedSubview:_gridStack];

    [self rebuildGrid];
}

- (void)persistIfNotPreview {
    _remote[@"buttons"] = [_buttons copy];
    if (!_previewMode) {
        [MRCustomStore upsertCustomRemote:_remote];
    }
}

- (UIColor *)colorForButtonName:(NSString *)name {
    NSString *lo = [name lowercaseString];
    if ([lo containsString:@"power"] || [lo containsString:@"off"] || [lo containsString:@"пит"] || [lo containsString:@"выкл"]) {
        return [UIColor systemRedColor];
    }
    if ([lo containsString:@"vol"] || [lo containsString:@"mute"] || [lo containsString:@"ok"] || [lo containsString:@"громк"]) {
        return MROCDarkTeal();
    }
    if ([lo containsString:@"cool"] || [lo containsString:@"холод"]) {
        return [UIColor systemBlueColor];
    }
    if ([lo containsString:@"heat"] || [lo containsString:@"тепл"]) {
        return [UIColor systemOrangeColor];
    }
    return MROCCardBg();
}

- (void)rebuildGrid {
    for (UIView *v in [_gridStack.arrangedSubviews copy]) {
        [_gridStack removeArrangedSubview:v];
        [v removeFromSuperview];
    }
    if (_buttons.count == 0) {
        UILabel *empty = [[UILabel alloc] init];
        empty.text = @"Кнопок пока нет.\nНажмите «+» сверху, чтобы добавить свою кнопку, или «Опции» → «Импорт .ir из буфера».";
        empty.textAlignment = NSTextAlignmentCenter;
        empty.numberOfLines = 0;
        empty.textColor = [UIColor secondaryLabelColor];
        empty.font = [UIFont systemFontOfSize:15];
        [_gridStack addArrangedSubview:empty];
        return;
    }

    for (NSUInteger i = 0; i < _buttons.count; i += 2) {
        UIStackView *row = [[UIStackView alloc] init];
        row.axis = UILayoutConstraintAxisHorizontal;
        row.distribution = UIStackViewDistributionFillEqually;
        row.spacing = 10;
        for (NSUInteger j = 0; j < 2; j++) {
            NSUInteger idx = i + j;
            if (idx >= _buttons.count) {
                [row addArrangedSubview:[[UIView alloc] init]];
                continue;
            }
            NSDictionary *bdict = _buttons[idx];
            NSString *bname = bdict[@"name"] ?: @"Btn";
            UIColor *bg = _editMode ? [UIColor systemPinkColor] : [self colorForButtonName:bname];
            UIColor *fg = [bg isEqual:MROCCardBg()] ? [UIColor labelColor] : [UIColor whiteColor];
            NSString *label = _editMode ? [NSString stringWithFormat:@"✕ %@", bname] : bname;

            UIButton *btn = [UIButton buttonWithType:UIButtonTypeSystem];
            btn.backgroundColor = bg;
            [btn setTitleColor:fg forState:UIControlStateNormal];
            [btn setTitle:label forState:UIControlStateNormal];
            btn.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
            btn.titleLabel.adjustsFontSizeToFitWidth = YES;
            btn.titleLabel.minimumScaleFactor = 0.65;
            btn.layer.cornerRadius = 16;
            [btn.heightAnchor constraintEqualToConstant:56].active = YES;
            btn.tag = (NSInteger)idx;
            [btn addTarget:self action:@selector(onButtonTap:) forControlEvents:UIControlEventTouchUpInside];
            [row addArrangedSubview:btn];
        }
        [_gridStack addArrangedSubview:row];
    }
}

- (void)onButtonTap:(UIButton *)sender {
    NSUInteger idx = (NSUInteger)sender.tag;
    if (idx >= _buttons.count) return;
    if (_editMode) {
        [_buttons removeObjectAtIndex:idx];
        [self persistIfNotPreview];
        [self rebuildGrid];
        return;
    }

    NSDictionary *d = _buttons[idx];
    NSString *bname = d[@"name"] ?: @"Btn";
    NSString *kind = d[@"kind"] ?: @"code";
    __weak typeof(self) weakSelf = self;

    if ([kind isEqualToString:@"raw"]) {
        uint32_t hz = [d[@"freq"] unsignedIntValue] ?: 38000u;
        [[MRIRDispatcher shared] sendRawUS:d[@"raw_us"] freq:hz completion:^(int rc, size_t bytes) {
            typeof(self) s = weakSelf;
            if (!s) return;
            NSString *msg = (rc == 0)
                ? [NSString stringWithFormat:@"OK: %@ (RAW %u Гц · %zu Б)", bname, hz, bytes]
                : [NSString stringWithFormat:@"Тест RAW: %@ (%zu Б, нет /dev/vayu-ir)", bname, bytes];
            [s->_statusBar flashMessage:msg ok:(rc == 0)];
        }];
    } else if ([kind isEqualToString:@"pronto"]) {
        [[MRIRDispatcher shared] sendPronto:d[@"pronto"] completion:^(int rc, size_t bytes, uint32_t hz, size_t pulses) {
            (void)pulses;
            typeof(self) s = weakSelf;
            if (!s) return;
            NSString *msg = (rc == 0)
                ? [NSString stringWithFormat:@"OK: %@ (Pronto %u Гц · %zu Б)", bname, hz, bytes]
                : [NSString stringWithFormat:@"Тест Pronto: %@ (%zu Б)", bname, bytes];
            [s->_statusBar flashMessage:msg ok:(rc == 0)];
        }];
    } else {
        vayu_ir_code_t c = {
            (vayu_ir_proto_t)[d[@"proto"] intValue],
            [d[@"addr"] unsignedIntValue],
            [d[@"cmd"] unsignedIntValue],
            [d[@"extra"] unsignedIntValue],
        };
        [[MRIRDispatcher shared] sendCode:c completion:^(int rc, size_t bytes, NSString *protoName) {
            typeof(self) s = weakSelf;
            if (!s) return;
            NSString *msg = (rc == 0)
                ? [NSString stringWithFormat:@"OK: %@ (%@ · %zu Б)", bname, protoName, bytes]
                : [NSString stringWithFormat:@"Тест: %@ (%@ · %zu Б)", bname, protoName, bytes];
            [s->_statusBar flashMessage:msg ok:(rc == 0)];
        }];
    }
}

- (void)onSavePreview {
    _previewMode = NO;
    [self persistIfNotPreview];
    _saveBanner.hidden = YES;
    [_statusBar flashMessage:@"Пульт сохранён в «Мои пульты» (работает офлайн)!" ok:YES];
}

- (void)onAddButton {
    MRAddButtonViewController *vc = [[MRAddButtonViewController alloc] init];
    __weak typeof(self) weakSelf = self;
    vc.onSave = ^(NSDictionary *buttonDict) {
        typeof(self) s = weakSelf;
        if (!s) return;
        [s->_buttons addObject:buttonDict];
        [s persistIfNotPreview];
        [s rebuildGrid];
    };
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:vc];
    [self presentViewController:nav animated:YES completion:nil];
}

- (void)onOptions {
    UIAlertController *ac = [UIAlertController alertControllerWithTitle:@"Опции пульта" message:nil preferredStyle:UIAlertControllerStyleActionSheet];
    [ac addAction:[UIAlertAction actionWithTitle:_editMode ? @"Завершить удаление кнопок" : @"Удалить кнопки"
                                           style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
        (void)a;
        self->_editMode = !self->_editMode;
        [self rebuildGrid];
    }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Переименовать пульт" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
        (void)a;
        UIAlertController *r = [UIAlertController alertControllerWithTitle:@"Название пульта" message:nil preferredStyle:UIAlertControllerStyleAlert];
        [r addTextFieldWithConfigurationHandler:^(UITextField *tf) { tf.text = self->_remote[@"name"]; }];
        [r addAction:[UIAlertAction actionWithTitle:@"Сохранить" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a2) {
            (void)a2;
            NSString *nt = r.textFields.firstObject.text;
            if (nt.length > 0) {
                self->_remote[@"name"] = nt;
                self.title = nt;
                [self persistIfNotPreview];
            }
        }]];
        [r addAction:[UIAlertAction actionWithTitle:@"Отмена" style:UIAlertActionStyleCancel handler:nil]];
        [self presentViewController:r animated:YES completion:nil];
    }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Импорт .ir (Flipper) из буфера" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
        (void)a;
        NSString *clip = [UIPasteboard generalPasteboard].string;
        NSArray *parsed = [MRCustomStore buttonsFromFlipperIRText:clip];
        if (parsed.count > 0) {
            [self->_buttons addObjectsFromArray:parsed];
            [self persistIfNotPreview];
            [self rebuildGrid];
            [self->_statusBar flashMessage:[NSString stringWithFormat:@"Импортировано %lu кнопок из .ir!", (unsigned long)parsed.count] ok:YES];
        } else {
            [self->_statusBar flashMessage:@"В буфере нет валидного Flipper .ir текста" ok:NO];
        }
    }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Экспорт .ir (Flipper) в буфер" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
        (void)a;
        self->_remote[@"buttons"] = [self->_buttons copy];
        [UIPasteboard generalPasteboard].string = [MRCustomStore exportFlipperIRText:self->_remote];
        [self->_statusBar flashMessage:@"Flipper .ir скопирован в буфер обмена!" ok:YES];
    }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"Отмена" style:UIAlertActionStyleCancel handler:nil]];
    [self presentViewController:ac animated:YES completion:nil];
}
@end

/* ---- Online Flipper-IRDB Catalog (9,001+ Remotes from GitHub!) ---- */

@interface MROnlineCatalogViewController () <UITableViewDataSource, UITableViewDelegate, UISearchBarDelegate>
@end

@implementation MROnlineCatalogViewController {
    UISearchBar *_searchBar;
    UISegmentedControl *_catSeg;
    UILabel *_infoLabel;
    UITableView *_table;
    UIActivityIndicatorView *_spinner;
    NSArray<NSString *> *_allPaths;
    NSArray<NSString *> *_filtered;
}

- (NSString *)cacheFilePath {
    NSString *dir = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
    return [dir stringByAppendingPathComponent:@"flipper_irdb_paths_v1.json"];
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"Онлайн-пульты (IRDB)";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];

    UIBarButtonItem *urlBtn = [[UIBarButtonItem alloc]
        initWithTitle:@"URL .ir" style:UIBarButtonItemStylePlain target:self action:@selector(onImportURL)];
    UIBarButtonItem *refBtn = [[UIBarButtonItem alloc]
        initWithBarButtonSystemItem:UIBarButtonSystemItemRefresh target:self action:@selector(onForceRefresh)];
    self.navigationItem.rightBarButtonItems = @[urlBtn, refBtn];

    _searchBar = [[UISearchBar alloc] init];
    _searchBar.translatesAutoresizingMaskIntoConstraints = NO;
    _searchBar.placeholder = @"Поиск среди 9 000+ пультов (Samsung, Ballu, LG, Epson...)";
    _searchBar.delegate = self;
    [self.view addSubview:_searchBar];

    _catSeg = [[UISegmentedControl alloc] initWithItems:@[@"Все", @"TVs", @"ACs", @"Audio", @"Projectors", @"Fans", @"LEDs"]];
    _catSeg.translatesAutoresizingMaskIntoConstraints = NO;
    _catSeg.selectedSegmentIndex = 0;
    [_catSeg addTarget:self action:@selector(applyFilter) forControlEvents:UIControlEventValueChanged];
    [self.view addSubview:_catSeg];

    _infoLabel = [[UILabel alloc] init];
    _infoLabel.translatesAutoresizingMaskIntoConstraints = NO;
    _infoLabel.font = [UIFont systemFontOfSize:12 weight:UIFontWeightMedium];
    _infoLabel.textColor = [UIColor secondaryLabelColor];
    _infoLabel.text = @"Загрузка каталога Flipper-IRDB...";
    [self.view addSubview:_infoLabel];

    _table = [[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStylePlain];
    _table.translatesAutoresizingMaskIntoConstraints = NO;
    _table.dataSource = self;
    _table.delegate = self;
    _table.keyboardDismissMode = UIScrollViewKeyboardDismissModeOnDrag;
    [self.view addSubview:_table];

    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleLarge];
    _spinner.translatesAutoresizingMaskIntoConstraints = NO;
    _spinner.hidesWhenStopped = YES;
    [self.view addSubview:_spinner];

    [NSLayoutConstraint activateConstraints:@[
        [_searchBar.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor],
        [_searchBar.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [_searchBar.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],

        [_catSeg.topAnchor constraintEqualToAnchor:_searchBar.bottomAnchor constant:6],
        [_catSeg.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:12],
        [_catSeg.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-12],

        [_infoLabel.topAnchor constraintEqualToAnchor:_catSeg.bottomAnchor constant:6],
        [_infoLabel.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:16],
        [_infoLabel.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-16],

        [_table.topAnchor constraintEqualToAnchor:_infoLabel.bottomAnchor constant:4],
        [_table.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [_table.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
        [_table.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],

        [_spinner.centerXAnchor constraintEqualToAnchor:_table.centerXAnchor],
        [_spinner.centerYAnchor constraintEqualToAnchor:_table.centerYAnchor],
    ]];

    [self loadCatalogForce:NO];
}

- (void)onForceRefresh { [self loadCatalogForce:YES]; }

- (void)loadCatalogForce:(BOOL)force {
    NSString *cpath = [self cacheFilePath];
    if (!force && [[NSFileManager defaultManager] fileExistsAtPath:cpath]) {
        NSData *d = [NSData dataWithContentsOfFile:cpath];
        NSArray *cached = d ? [NSJSONSerialization JSONObjectWithData:d options:0 error:nil] : nil;
        if ([cached isKindOfClass:[NSArray class]] && cached.count > 100) {
            _allPaths = cached;
            [self applyFilter];
            return;
        }
    }

    [_spinner startAnimating];
    _infoLabel.text = @"Загрузка индекса GitHub (Lucaslhm/Flipper-IRDB)...";
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:kFlipperTreeURL]];
    [req setValue:@"MiRemote-HakiOS/2.8" forHTTPHeaderField:@"User-Agent"];
    req.timeoutInterval = 25.0;

    __weak typeof(self) weakSelf = self;
    [[[NSURLSession sharedSession] dataTaskWithRequest:req completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
        (void)resp;
        NSMutableArray<NSString *> *paths = nil;
        NSString *errMsg = nil;
        if (err || !data) {
            errMsg = [NSString stringWithFormat:@"Нет сети / ошибка GitHub: %@", err.localizedDescription ?: @"empty"];
        } else {
            NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
            NSArray *tree = [obj isKindOfClass:[NSDictionary class]] ? obj[@"tree"] : nil;
            if ([tree isKindOfClass:[NSArray class]]) {
                paths = [NSMutableArray arrayWithCapacity:9500];
                for (NSDictionary *item in tree) {
                    NSString *p = item[@"path"];
                    if ([p isKindOfClass:[NSString class]] && [p hasSuffix:@".ir"]) {
                        [paths addObject:p];
                    }
                }
                if (paths.count > 0) {
                    NSData *j = [NSJSONSerialization dataWithJSONObject:paths options:0 error:nil];
                    [j writeToFile:[weakSelf cacheFilePath] atomically:YES];
                }
            } else {
                errMsg = @"Лимит GitHub API или неверный ответ. Используйте «URL .ir».";
            }
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            typeof(self) s = weakSelf;
            if (!s) return;
            [s->_spinner stopAnimating];
            if (paths.count > 0) {
                s->_allPaths = paths;
                [s applyFilter];
            } else {
                s->_infoLabel.text = errMsg ?: @"Ошибка загрузки каталога";
            }
        });
    }] resume];
}

- (void)applyFilter {
    NSString *q = [_searchBar.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSString *catPrefix = nil;
    switch (_catSeg.selectedSegmentIndex) {
    case 1: catPrefix = @"TVs/"; break;
    case 2: catPrefix = @"ACs/"; break;
    case 3: catPrefix = @"Audio"; break;
    case 4: catPrefix = @"Projectors/"; break;
    case 5: catPrefix = @"Fans/"; break;
    case 6: catPrefix = @"LEDs/"; break;
    default: break;
    }

    NSMutableArray<NSString *> *res = [NSMutableArray array];
    for (NSString *p in _allPaths) {
        if (catPrefix && ![p hasPrefix:catPrefix]) continue;
        if (q.length > 0 && [p rangeOfString:q options:NSCaseInsensitiveSearch].location == NSNotFound) continue;
        [res addObject:p];
        if (res.count >= 400) break; /* keep table blazing fast at 120 Hz */
    }
    _filtered = res;
    _infoLabel.text = [NSString stringWithFormat:@"Найдено: %lu%s (всего в Flipper-IRDB: %lu)",
                       (unsigned long)_filtered.count, _filtered.count >= 400 ? "+" : "",
                       (unsigned long)_allPaths.count];
    [_table reloadData];
}

- (void)searchBar:(UISearchBar *)sb textDidChange:(NSString *)text { (void)sb; (void)text; [self applyFilter]; }
- (void)searchBarSearchButtonClicked:(UISearchBar *)sb { [sb resignFirstResponder]; [self applyFilter]; }

- (void)downloadIRFromURLString:(NSString *)urlStr displayName:(NSString *)disp source:(NSString *)src {
    NSURL *url = [NSURL URLWithString:urlStr];
    if (!url) {
        _infoLabel.text = @"Некорректный URL";
        return;
    }
    [_spinner startAnimating];
    _infoLabel.text = [NSString stringWithFormat:@"Скачиваю %@...", disp];

    __weak typeof(self) weakSelf = self;
    [[[NSURLSession sharedSession] dataTaskWithURL:url completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
        (void)resp;
        NSString *text = (!err && data) ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
        NSArray *btns = text ? [MRCustomStore buttonsFromFlipperIRText:text] : @[];
        dispatch_async(dispatch_get_main_queue(), ^{
            typeof(self) s = weakSelf;
            if (!s) return;
            [s->_spinner stopAnimating];
            if (btns.count == 0) {
                s->_infoLabel.text = err ? err.localizedDescription : @"Файл пустой или не содержит поддерживаемых ИК-кодов";
                return;
            }
            NSString *rid = [NSString stringWithFormat:@"custom_%@", [[NSUUID UUID] UUIDString]];
            NSDictionary *rem = @{
                @"id": rid,
                @"name": disp,
                @"source": src,
                @"buttons": btns,
            };
            MRCustomRemoteViewController *vc = [[MRCustomRemoteViewController alloc] initWithRemote:rem previewMode:YES];
            [s.navigationController pushViewController:vc animated:YES];
        });
    }] resume];
}

- (void)onImportURL {
    UIAlertController *a = [UIAlertController alertControllerWithTitle:@"Скачать .ir по ссылке"
                                                               message:@"Вставьте прямой URL на Flipper Zero .ir файл (HTTP/HTTPS):"
                                                        preferredStyle:UIAlertControllerStyleAlert];
    [a addTextFieldWithConfigurationHandler:^(UITextField *tf) {
        tf.placeholder = @"https://raw.githubusercontent.com/.../remote.ir";
        tf.keyboardType = UIKeyboardTypeURL;
    }];
    [a addAction:[UIAlertAction actionWithTitle:@"Скачать" style:UIAlertActionStyleDefault handler:^(UIAlertAction *act) {
        (void)act;
        NSString *u = [a.textFields.firstObject.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        if (u.length > 0) {
            NSString *fname = [[u lastPathComponent] stringByDeletingPathExtension] ?: @"Онлайн-пульт";
            [self downloadIRFromURLString:u displayName:fname source:u];
        }
    }]];
    [a addAction:[UIAlertAction actionWithTitle:@"Отмена" style:UIAlertActionStyleCancel handler:nil]];
    [self presentViewController:a animated:YES completion:nil];
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)sec { (void)tv; (void)sec; return (NSInteger)_filtered.count; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip {
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"o"];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"o"];
    NSString *path = _filtered[(NSUInteger)ip.row];
    NSString *fname = [[[path lastPathComponent] stringByDeletingPathExtension] stringByReplacingOccurrencesOfString:@"_" withString:@" "];
    cell.textLabel.text = fname;
    cell.textLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
    cell.detailTextLabel.text = [path stringByDeletingLastPathComponent];
    cell.detailTextLabel.textColor = [UIColor secondaryLabelColor];
    cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip {
    [tv deselectRowAtIndexPath:ip animated:YES];
    NSString *path = _filtered[(NSUInteger)ip.row];
    NSString *enc = [path stringByAddingPercentEncodingWithAllowedCharacters:[NSCharacterSet URLPathAllowedCharacterSet]];
    NSString *url = [kFlipperRawPrefix stringByAppendingString:(enc ?: path)];
    NSString *disp = [[[path lastPathComponent] stringByDeletingPathExtension] stringByReplacingOccurrencesOfString:@"_" withString:@" "];
    [self downloadIRFromURLString:url displayName:disp source:[NSString stringWithFormat:@"Flipper-IRDB · %@", path]];
}
@end
