#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include "IDK.h"

using namespace idk;

// ============================================================ world -> screen

static bool worldToScreen(const FVector &w, const Camera &cam, CGSize size, CGPoint *out) {
    if (!cam.valid) return false;
    const float DEG = 3.14159265358979323846f / 180.f;

    float cy = cosf(cam.rot.Yaw * DEG),   sy = sinf(cam.rot.Yaw * DEG);
    float cp = cosf(cam.rot.Pitch * DEG), sp = sinf(cam.rot.Pitch * DEG);
    float cr = cosf(cam.rot.Roll * DEG),  sr = sinf(cam.rot.Roll * DEG);

    // camera basis (UE: X forward, Y right, Z up)
    FVector fwd   (cp * cy,                 cp * sy,                 sp);
    FVector right (sr * sp * cy - cr * sy,  sr * sp * sy + cr * cy, -sr * cp);
    FVector up    (-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp);

    FVector d = w - cam.loc;
    float f = d.dot(fwd);
    if (f < 1.f) return false;

    float x = d.dot(right);
    float y = d.dot(up);

    float W = size.width, H = size.height;
    float hfov = cam.fov * DEG;
    if (hfov < 0.1f || hfov > 3.0f) hfov = 90.f * DEG;
    float focal = (W * 0.5f) / tanf(hfov * 0.5f);

    out->x = W * 0.5f + (x / f) * focal;
    out->y = H * 0.5f - (y / f) * focal;
    return out->x > -2000 && out->x < W + 2000 && out->y > -2000 && out->y < H + 2000;
}

// ============================================================ esp view

@class IDKRootView;

@interface IDKESPView : UIView
@end

@implementation IDKESPView {
    CADisplayLink *_link;
}

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.userInteractionEnabled = NO;
        self.contentMode = UIViewContentModeRedraw;
        _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick)];
        [_link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
    }
    return self;
}

- (void)tick {
    if (panicActive()) { self.hidden = YES; return; }
    self.hidden = !config().enabled;
    if (config().enabled) [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect {
    if (panicActive() || !config().enabled) return;
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (!ctx) return;

    Camera cam;
    if (!readCamera(cam) || !cam.valid) return;

    std::vector<PlayerEntry> players;
    collectPlayers(players);

    CGSize size = self.bounds.size;
    const float fsz = config().fontSize > 6 ? config().fontSize : 11.f;

    for (const PlayerEntry &p : players) {
        CGPoint feet, head;
        if (!worldToScreen(p.pos, cam, size, &feet)) continue;
        if (!worldToScreen(p.head, cam, size, &head)) continue;

        float h = feet.y - head.y;
        if (h < 6 || h > size.height) continue;
        float w = h * 0.55f;
        CGRect box = CGRectMake(feet.x - w * 0.5f, head.y, w, h);

        UIColor *col = [UIColor colorWithRed:0.55 green:1.0 blue:0.75 alpha:0.95];

        CGContextSetStrokeColorWithColor(ctx, col.CGColor);
        CGContextSetLineWidth(ctx, 1.2);
        if (config().box) CGContextStrokeRect(ctx, box);

        if (config().health) {
            float hp = (p.health > 0 && p.health <= 100.f) ? p.health : 100.f;
            float ratio = hp / 100.f;
            if (ratio < 0) ratio = 0;
            if (ratio > 1) ratio = 1;
            CGRect barBack = CGRectMake(box.origin.x - 5, box.origin.y, 2.5, box.size.height);
            CGRect barFill = CGRectMake(barBack.origin.x, barBack.origin.y + barBack.size.height * (1 - ratio),
                                        barBack.size.width, barBack.size.height * ratio);
            CGContextSetFillColorWithColor(ctx, [UIColor colorWithWhite:0 alpha:0.5].CGColor);
            CGContextFillRect(ctx, barBack);
            UIColor *hcol = ratio > 0.6 ? [UIColor colorWithRed:0.35 green:1 blue:0.45 alpha:1]
                                        : (ratio > 0.3 ? [UIColor colorWithRed:1 green:0.85 blue:0.3 alpha:1]
                                                       : [UIColor colorWithRed:1 green:0.35 blue:0.35 alpha:1]);
            CGContextSetFillColorWithColor(ctx, hcol.CGColor);
            CGContextFillRect(ctx, barFill);
        }

        NSMutableArray *lines = [NSMutableArray array];
        if (config().names && p.name.size()) {
            [lines addObject:[NSString stringWithUTF8String:p.name.c_str()] ?: @""];
        }
        if (config().distance) {
            [lines addObject:[NSString stringWithFormat:@"%.0fm", p.distance]];
        }
        if (lines.count) {
            NSString *txt = [lines componentsJoinedByString:@" | "];
            NSDictionary *attrs = @{
                NSFontAttributeName: [UIFont boldSystemFontOfSize:fsz],
                NSForegroundColorAttributeName: col
            };
            CGSize ts = [txt sizeWithAttributes:attrs];
            [txt drawAtPoint:CGPointMake(box.origin.x + box.size.width * 0.5f - ts.width * 0.5f,
                                         box.origin.y - ts.height - 2)
              withAttributes:attrs];
        }

        if (config().skeleton) {
            // simple 3-line bone placeholder (head -> center -> feet)
            CGPoint mid = CGPointMake(feet.x, head.y + h * 0.45f);
            CGContextMoveToPoint(ctx, head.x, head.y);
            CGContextAddLineToPoint(ctx, mid.x, mid.y);
            CGContextAddLineToPoint(ctx, feet.x, feet.y);
            CGContextStrokePath(ctx);
        }
    }
}

@end

// ============================================================ root view (hit-test gating)

@interface IDKRootView : UIView
@property (nonatomic, weak) UIView *menuLayer;
@end

@implementation IDKRootView
- (UIView *)hitTest:(CGPoint)point withEvent:(UIEvent *)event {
    UIView *v = [super hitTest:point withEvent:event];
    // only the menu layer and its subviews may take touches; everything else passes through
    if (v && v != self && [v isDescendantOfView:self.menuLayer]) return v;
    return nil;
}
@end

// ============================================================ menu

static UIColor *IDKAccent(void) { return [UIColor colorWithRed:0.62 green:0.42 blue:1.0 alpha:1.0]; }

@interface IDKMenuView : UIView
@property (nonatomic, strong) UIButton *header;
@property (nonatomic, strong) UIView   *body;
@property (nonatomic, assign) BOOL      open;
@end

@implementation IDKMenuView {
    NSMutableArray<UISwitch *> *_switches;
    UILabel *_status;
}

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    _switches = [NSMutableArray array];

    self.layer.cornerRadius = 14;
    self.layer.borderWidth = 1;
    self.layer.borderColor = [IDKAccent() colorWithAlphaComponent:0.55].CGColor;
    self.backgroundColor = [UIColor colorWithRed:0.07 green:0.06 blue:0.12 alpha:0.94];
    self.clipsToBounds = YES;

    _header = [UIButton buttonWithType:UIButtonTypeCustom];
    _header.frame = CGRectMake(0, 0, frame.size.width, 42);
    [_header setTitle:@"IDK PLUS  ·  ESP" forState:UIControlStateNormal];
    [_header setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    _header.titleLabel.font = [UIFont boldSystemFontOfSize:13];
    _header.backgroundColor = [IDKAccent() colorWithAlphaComponent:0.22];
    [_header addTarget:self action:@selector(toggle) forControlEvents:UIControlEventTouchUpInside];
    [self addSubview:_header];

    UIPanGestureRecognizer *pan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handlePan:)];
    [_header addGestureRecognizer:pan];

    _body = [[UIView alloc] initWithFrame:CGRectMake(0, 42, frame.size.width, frame.size.height - 42)];
    [self addSubview:_body];

    CGFloat y = 8;
    [self addRow:@"تفعيل ESP" key:@"enabled" y:&y];
    [self addRow:@"صناديق" key:@"box" y:&y];
    [self addRow:@"الاسم" key:@"names" y:&y];
    [self addRow:@"المسافة" key:@"distance" y:&y];
    [self addRow:@"الصحة" key:@"health" y:&y];
    [self addRow:@"الهيكل" key:@"skeleton" y:&y];

    UIButton *panic = [UIButton buttonWithType:UIButtonTypeCustom];
    panic.frame = CGRectMake(12, y + 6, frame.size.width - 24, 34);
    [panic setTitle:@"إخفاء فوري (Panic)" forState:UIControlStateNormal];
    panic.titleLabel.font = [UIFont boldSystemFontOfSize:12];
    panic.backgroundColor = [UIColor colorWithRed:0.75 green:0.18 blue:0.22 alpha:0.9];
    panic.layer.cornerRadius = 8;
    [panic addTarget:self action:@selector(doPanic) forControlEvents:UIControlEventTouchUpInside];
    [_body addSubview:panic];

    UIButton *dumpBtn = [UIButton buttonWithType:UIButtonTypeCustom];
    dumpBtn.frame = CGRectMake(12, y + 46, frame.size.width - 24, 30);
    [dumpBtn setTitle:@"عرض الأوفستات" forState:UIControlStateNormal];
    dumpBtn.titleLabel.font = [UIFont boldSystemFontOfSize:12];
    dumpBtn.backgroundColor = [UIColor colorWithWhite:1 alpha:0.12];
    dumpBtn.layer.cornerRadius = 8;
    [dumpBtn addTarget:self action:@selector(showOffsets) forControlEvents:UIControlEventTouchUpInside];
    [_body addSubview:dumpBtn];

    _status = [[UILabel alloc] initWithFrame:CGRectMake(12, y + 82, frame.size.width - 24, 30)];
    _status.font = [UIFont systemFontOfSize:9];
    _status.numberOfLines = 2;
    _status.textColor = [UIColor colorWithWhite:0.75 alpha:1];
    [_body addSubview:_status];

    [NSTimer scheduledTimerWithTimeInterval:1.0 repeats:YES block:^(NSTimer *t) {
        [self refreshStatus];
    }];

    self.frame = CGRectMake(frame.origin.x, frame.origin.y, frame.size.width, 42);
    _body.hidden = YES;
    return self;
}

- (void)refreshStatus {
    GameGraph &g = graph();
    _status.text = [NSString stringWithFormat:@"world %@ · actors %d · cam %@",
                    g.world ? @"✓" : @"✗", g.actorCount,
                    offsets().cameraCache >= 0 ? @"✓" : @"✗"];
}

- (void)addRow:(NSString *)title key:(NSString *)key y:(CGFloat *)yPtr {
    CGFloat y = *yPtr;
    UILabel *l = [[UILabel alloc] initWithFrame:CGRectMake(12, y + 6, self.bounds.size.width - 70, 24)];
    l.text = title;
    l.textColor = [UIColor whiteColor];
    l.font = [UIFont systemFontOfSize:12];
    [_body addSubview:l];

    UISwitch *sw = [[UISwitch alloc] initWithFrame:CGRectMake(self.bounds.size.width - 58, y, 46, 26)];
    sw.transform = CGAffineTransformMakeScale(0.72, 0.72);
    sw.onTintColor = IDKAccent();
    NSString *storageKey = [@"idk." stringByAppendingString:key];
    sw.on = [[NSUserDefaults standardUserDefaults] objectForKey:storageKey]
                ? [[NSUserDefaults standardUserDefaults] boolForKey:storageKey]
                : YES;
    sw.tag = _switches.count;
    [sw addTarget:self action:@selector(switchChanged:) forControlEvents:UIControlEventValueChanged];
    [_body addSubview:sw];
    [_switches addObject:sw];

    [_switches[_switches.count - 1] setAccessibilityIdentifier:key];
    *yPtr = y + 34;
}

- (void)switchChanged:(UISwitch *)sw {
    NSString *key = sw.accessibilityIdentifier;
    NSString *storageKey = [@"idk." stringByAppendingString:key];
    [[NSUserDefaults standardUserDefaults] setBool:sw.isOn forKey:storageKey];

    if ([key isEqualToString:@"enabled"])       config().enabled    = sw.isOn;
    else if ([key isEqualToString:@"box"])      config().box        = sw.isOn;
    else if ([key isEqualToString:@"names"])    config().names      = sw.isOn;
    else if ([key isEqualToString:@"distance"]) config().distance   = sw.isOn;
    else if ([key isEqualToString:@"health"])   config().health     = sw.isOn;
    else if ([key isEqualToString:@"skeleton"]) config().skeleton   = sw.isOn;
}

- (void)toggle {
    _open = !_open;
    CGRect f = self.frame;
    f.size.height = _open ? 42 + 34 * 6 + 130 : 42;
    [UIView animateWithDuration:0.22 animations:^{
        self.frame = f;
    }];
    _body.hidden = !_open;
}

- (void)showOffsets {
    std::string js = reportText();
    NSString *txt = [NSString stringWithUTF8String:js.c_str()] ?: @"—";
    UIAlertController *a = [UIAlertController alertControllerWithTitle:@"IDK offsets"
                                                              message:txt
                                                       preferredStyle:UIAlertControllerStyleAlert];
    [a addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
    UIViewController *vc = self.window.rootViewController;
    [vc presentViewController:a animated:YES completion:nil];
}

- (void)doPanic {
    panicMode();
    self.hidden = YES;
    [[NSUserDefaults standardUserDefaults] setBool:YES forKey:@"idk.panicked"];
    [[NSUserDefaults standardUserDefaults] synchronize];
}

- (void)handlePan:(UIPanGestureRecognizer *)g {
    CGPoint t = [g translationInView:self.superview];
    CGPoint c = self.center;
    self.center = CGPointMake(c.x + t.x, c.y + t.y);
    [g setTranslation:CGPointZero inView:self.superview];
}

@end

// ============================================================ overlay window

static UIWindow    *g_window = nil;
static IDKESPView  *g_esp    = nil;
static IDKMenuView *g_menu   = nil;

void idk::startOverlay() {
    void (^build)(void) = ^{
        if (g_window) return;
        CGRect bounds = [UIScreen mainScreen].bounds;
        g_window = [[UIWindow alloc] initWithFrame:bounds];
        g_window.windowLevel = UIWindowLevelAlert + 10;
        g_window.backgroundColor = [UIColor clearColor];
        g_window.rootViewController = [[UIViewController alloc] init];
        g_window.rootViewController.view.backgroundColor = [UIColor clearColor];

        IDKRootView *root = [[IDKRootView alloc] initWithFrame:bounds];
        root.backgroundColor = [UIColor clearColor];
        root.userInteractionEnabled = YES;

        g_esp = [[IDKESPView alloc] initWithFrame:bounds];
        [root addSubview:g_esp];

        UIView *menuLayer = [[UIView alloc] initWithFrame:bounds];
        menuLayer.backgroundColor = [UIColor clearColor];
        menuLayer.userInteractionEnabled = YES;
        root.menuLayer = menuLayer;

        g_menu = [[IDKMenuView alloc] initWithFrame:CGRectMake(14, 90, 236, 42)];
        [menuLayer addSubview:g_menu];
        [root addSubview:menuLayer];

        g_window.rootViewController.view = root;
        g_window.hidden = NO;

        // restore settings
        NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
        if ([d objectForKey:@"idk.panicked"] && [d boolForKey:@"idk.panicked"]) {
            g_window.hidden = YES;
        }
    };

    if ([NSThread isMainThread]) build();
    else dispatch_async(dispatch_get_main_queue(), build);
}

void idk::stopOverlay() {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (g_window) {
            g_window.hidden = YES;
            g_window = nil;
            g_esp = nil;
            g_menu = nil;
        }
    });
}
