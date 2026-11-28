#import "RFScopeView.h"

#import "RFPanel+Core.h"

#include <algorithm>
#include <cmath>
#include <optional>

using namespace rigface;

namespace {

constexpr CGFloat HANDLE_H = 24;           // the passband's shift strip: a finger's worth
constexpr CGFloat EDGE_TOL = 14;           // how near a passband edge a touch grabs it
constexpr CGFloat SCALE_H = 20;

enum class Grab { PAN, LO, HI, SHIFT, SPOT };

struct Flag {
    CGRect box;
    size_t index;
};

UIColor *rgba(double r, double g, double b, double a = 1.0)
{
    return [UIColor colorWithRed:r green:g blue:b alpha:a];
}

UIFont *mono(CGFloat size, bool bold = true)
{
    return [UIFont monospacedSystemFontOfSize:size weight:bold ? UIFontWeightSemibold : UIFontWeightRegular];
}

CGFloat advance(NSString *s, UIFont *font)
{
    return [s sizeWithAttributes:@{NSFontAttributeName: font}].width;
}

/// Text with its baseline at y; align 0 starts at x, 0.5 centres on it, 1 ends there.
void text(NSString *s, CGFloat x, CGFloat y, UIFont *font, UIColor *color, CGFloat align = 0)
{
    NSDictionary *attr = @{NSFontAttributeName: font, NSForegroundColorAttributeName: color};
    const CGFloat w = align > 0 ? [s sizeWithAttributes:attr].width : 0;
    [s drawAtPoint:CGPointMake(x - w * align, y - font.ascender) withAttributes:attr];
}

NSString *ns(const std::string &s)
{
    return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

void line(CGContextRef c, CGFloat x0, CGFloat y0, CGFloat x1, CGFloat y1)
{
    CGContextMoveToPoint(c, x0, y0);
    CGContextAddLineToPoint(c, x1, y1);
}

}  // namespace

@implementation RFScopeView {
    __weak RFPanel *_panel;
    std::vector<Flag> _flags;              // where the spots were drawn
    CGFloat _specH;                        // height of the spectrum at the last draw
    // a drag under way
    Grab _grab;
    int64_t _dragCenter;
    double _dragLo, _dragHi;
    NSTimeInterval _stripTap;              // the last tap on the shift strip
}

- (instancetype)initWithPanel:(RFPanel *)panel
{
    if ((self = [super initWithFrame:CGRectZero])) {
        _panel = panel;
        self.opaque = YES;
        self.backgroundColor = UIColor.blackColor;
        self.contentMode = UIViewContentModeRedraw;
        self.multipleTouchEnabled = NO;
        UIPanGestureRecognizer *pan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(onPan:)];
        pan.maximumNumberOfTouches = 1;
        [self addGestureRecognizer:pan];
        [self addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(onTap:)]];
        [self addGestureRecognizer:[[UILongPressGestureRecognizer alloc] initWithTarget:self
                                                                                 action:@selector(onHold:)]];
    }
    return self;
}

// ---- geometry: what the core's state means on screen

- (double)mark { return _panel.core->display.offset; }

- (double)hzPerPoint
{
    return double(_panel.core->scope.rate) / std::max<CGFloat>(1, self.bounds.size.width);
}

/// The frequency under x, Hz.
- (double)frequencyAt:(CGFloat)x
{
    const ScopeModel &m = _panel.core->scope;
    return double(m.center) + (x / std::max<CGFloat>(1, self.bounds.size.width) - 0.5) * m.rate;
}

- (std::optional<size_t>)spotAt:(CGPoint)p
{
    for (auto f = _flags.rbegin(); f != _flags.rend(); ++f)
        if (CGRectContainsPoint(CGRectInset(f->box, -6, -6), p))
            return f->index;
    return std::nullopt;
}

/// What a touch at p would grab: a spot's flag, a passband edge, the shift
/// strip along the top of the passband, or else the whole display.
- (Grab)grabAt:(CGPoint)p
{
    if ([self spotAt:p])
        return Grab::SPOT;
    if (p.y < 0 || p.y >= _specH)
        return Grab::PAN;
    const IOSPanel *core = _panel.core;
    const Display &d = core->display;
    const double w = std::max<CGFloat>(1, self.bounds.size.width), rate = core->scope.rate;
    const double x0 = ((d.offset + d.lo) / rate + 0.5) * w, x1 = ((d.offset + d.hi) / rate + 0.5) * w;
    if (p.y < HANDLE_H && p.x > x0 + 2 && p.x < x1 - 2 && x1 - x0 > 3 * EDGE_TOL)
        return Grab::SHIFT;
    const double d0 = std::fabs(p.x - x0), d1 = std::fabs(p.x - x1);
    if (std::min(d0, d1) <= EDGE_TOL)
        return d0 < d1 || (d0 == d1 && p.x < x0) ? Grab::LO : Grab::HI;
    if (p.y < HANDLE_H && p.x > x0 && p.x < x1)    // too narrow for a separate strip
        return Grab::SHIFT;
    return Grab::PAN;
}

// ---- touch

- (void)onPan:(UIPanGestureRecognizer *)g
{
    IOSPanel *core = _panel.core;
    if (g.state == UIGestureRecognizerStateBegan) {
        // where the finger came down, not where the drag was recognised
        const CGPoint now = [g locationInView:self], moved = [g translationInView:self];
        _grab = [self grabAt:CGPointMake(now.x - moved.x, now.y - moved.y)];
        _dragCenter = core->scope.center;
        _dragLo = core->display.lo;
        _dragHi = core->display.hi;
        return;
    }
    if (g.state != UIGestureRecognizerStateChanged)
        return;
    const double dhz = [g translationInView:self].x * [self hzPerPoint];
    switch (_grab) {
    case Grab::PAN:
    case Grab::SPOT:
        core->on_scope_tune(double(_dragCenter) - dhz + [self mark], false, [self hzPerPoint]);
        break;
    case Grab::LO: core->set_passband(_dragLo + dhz, _dragHi, false); break;
    case Grab::HI: core->set_passband(_dragLo, _dragHi + dhz, false); break;
    case Grab::SHIFT: core->set_passband(_dragLo + dhz, _dragHi + dhz, true); break;
    }
}

- (void)onTap:(UITapGestureRecognizer *)g
{
    IOSPanel *core = _panel.core;
    const CGPoint p = [g locationInView:self];
    switch ([self grabAt:p]) {
    case Grab::SPOT:
        if (const auto i = [self spotAt:p])
            core->tune_spot(*i);
        break;
    case Grab::SHIFT: {                    // the strip does not tune; double-tap it to reset
        const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
        if (now - _stripTap < 0.4) {
            _stripTap = 0;
            core->reset_passband();
        } else {
            _stripTap = now;
        }
        break;
    }
    default: core->on_scope_tune([self frequencyAt:p.x], true, [self hzPerPoint]); break;
    }
}

- (void)onHold:(UILongPressGestureRecognizer *)g
{
    if (g.state != UIGestureRecognizerStateBegan)
        return;
    IOSPanel *core = _panel.core;
    const double grid = std::max(core->step(), 100);
    core->set_other_freq(std::round([self frequencyAt:[g locationInView:self].x] / grid) * grid);
}

// ---- drawing

- (void)drawRect:(CGRect)dirty
{
    IOSPanel *core = _panel.core;
    CGContextRef c = UIGraphicsGetCurrentContext();
    if (!core || !c)
        return;
    const ScopeModel &m = core->scope;
    const Display &d = core->display;
    const bool live = core->now.live;
    const CGFloat w = self.bounds.size.width, h = self.bounds.size.height;
    const CGFloat specH = std::max<CGFloat>(40, std::floor((h - SCALE_H) * 0.42));
    const CGFloat wfY = specH + SCALE_H;
    _specH = specH;
    const double rate = m.rate, mark = d.offset;

    [rgba(0.012, 0.03, 0.07) setFill];
    CGContextFillRect(c, CGRectMake(0, 0, w, specH));
    CGContextSetLineWidth(c, 1);

    auto fx = [&](double off) { return CGFloat((off / rate + 0.5) * w); };
    auto fabsx = [&](double f) { return fx(f - double(m.center)); };    // absolute Hz to x
    auto px = [](CGFloat x) { return std::round(x) + 0.5; };            // onto a pixel's centre
    const double hzLo = double(m.center) - rate / 2.0, hzHi = double(m.center) + rate / 2.0;

    // outside the amateur bands: a faint red wash over the spectrum
    if (!core->plan.empty()) {
        std::vector<std::pair<CGFloat, CGFloat>> in;    // band spans on screen, sorted
        for (const PlanSegment &s : core->plan)
            if (s.kind == PlanSegment::BAND)
                in.emplace_back(std::max<CGFloat>(0, fabsx(s.lo)), std::min(w, fabsx(s.hi)));
        std::sort(in.begin(), in.end());
        [rgba(0.6, 0.08, 0.08, 0.16) setFill];
        CGFloat x = 0;
        for (const auto &[a, b] : in) {
            if (a > x)
                CGContextFillRect(c, CGRectMake(x, 0, a - x, specH));
            x = std::max(x, b);
        }
        if (x < w)
            CGContextFillRect(c, CGRectMake(x, 0, w - x, specH));
    }

    // frequency grid and labels
    double step = 2e5;
    for (double s : {1e3, 2e3, 5e3, 1e4, 2e4, 5e4, 1e5, 2e5})
        if (rate / s <= std::max(4.0, w / 110.0)) {
            step = s;
            break;
        }
    [rgba(0.05, 0.06, 0.08) setFill];
    CGContextFillRect(c, CGRectMake(0, specH, w, SCALE_H));
    UIFont *small = mono(10, false);
    for (double f = std::ceil(hzLo / step) * step; f < hzHi; f += step) {
        const CGFloat x = px(fabsx(f));
        [rgba(0.5, 0.65, 0.9, 0.16) setStroke];
        line(c, x, 0, x, specH);
        CGContextStrokePath(c);
        if (28 < x && x < w - 28)
            text([NSString stringWithFormat:@"%.3f", f / 1e6], x, specH + 14, small, rgba(0.62, 0.69, 0.78), 0.5);
    }

    // band plan: sub-band bars along the bottom of the scale, band edges in red
    for (int pass = 0; pass < 2; ++pass)
        for (const PlanSegment &s : core->plan) {
            if ((s.kind == PlanSegment::BAND) != (pass == 0) || s.hi < hzLo || s.lo > hzHi)
                continue;
            switch (s.kind) {
            case PlanSegment::BAND: [rgba(0.6, 0.65, 0.72, 0.45) setFill]; break;
            case PlanSegment::CW: [rgba(1.0, 0.72, 0.25, 0.8) setFill]; break;
            case PlanSegment::DIGI: [rgba(0.3, 0.88, 0.55, 0.8) setFill]; break;
            case PlanSegment::PHONE: [rgba(0.82, 0.45, 1.0, 0.8) setFill]; break;
            }
            const CGFloat a = std::max<CGFloat>(0, fabsx(s.lo)), b = std::min(w, fabsx(s.hi));
            CGContextFillRect(c, CGRectMake(a, specH + SCALE_H - 3, std::max<CGFloat>(1, b - a), 3));
        }
    [rgba(1.0, 0.25, 0.2, 0.7) setStroke];
    for (const PlanSegment &s : core->plan) {
        if (s.kind != PlanSegment::BAND)
            continue;
        for (double e : {s.lo, s.hi})
            if (hzLo <= e && e <= hzHi)
                line(c, px(fabsx(e)), 0, px(fabsx(e)), specH + SCALE_H);
    }
    CGContextStrokePath(c);

    // dB grid
    const double top = m.floor + 62, bottom = m.floor - 8;
    auto fy = [&](double level) {
        return CGFloat(std::max(0.0, std::min(double(specH), specH * (top - level) / (top - bottom))));
    };
    for (double g = std::ceil(bottom / 10) * 10; g < top; g += 10) {
        const CGFloat y = px(specH * (top - g) / (top - bottom));
        [rgba(0.5, 0.65, 0.9, 0.13) setStroke];
        line(c, 0, y, w, y);
        CGContextStrokePath(c);
        text([NSString stringWithFormat:@"%d", int(g)], 3, y - 2, small, rgba(0.6, 0.68, 0.78, 0.7));
    }

    // receiver passband, its shift strip and its draggable edges
    const CGFloat x0 = fx(mark + d.lo), x1 = fx(mark + d.hi);
    [rgba(0.35, 0.6, 1.0, 0.22) setFill];
    CGContextFillRect(c, CGRectMake(x0, 0, std::max<CGFloat>(2, x1 - x0), specH));
    [rgba(0.45, 0.7, 1.0, 0.35) setFill];
    CGContextFillRect(c, CGRectMake(x0, 0, std::max<CGFloat>(2, x1 - x0), HANDLE_H));
    [rgba(0.6, 0.8, 1.0, 0.55) setStroke];
    for (CGFloat e : {x0, x1})
        line(c, px(e), 0, px(e), specH);
    CGContextStrokePath(c);

    // spectrum trace
    if (live && m.db) {
        CGMutablePathRef path = CGPathCreateMutable();
        CGPathMoveToPoint(path, nullptr, 0, specH);
        for (int i = 0; i < BINS; ++i)
            CGPathAddLineToPoint(path, nullptr, (i + 0.5) * (w / BINS), fy((*m.db)[size_t(i)]));
        CGPathAddLineToPoint(path, nullptr, w, specH);
        CGPathCloseSubpath(path);
        CGContextSaveGState(c);
        CGContextAddPath(c, path);
        CGContextClip(c);
        CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
        const CGFloat stops[] = {0.45, 0.75, 1.0, 0.85, 0.05, 0.25, 0.7, 0.35};
        CGGradientRef grad = CGGradientCreateWithColorComponents(rgb, stops, nullptr, 2);
        CGContextDrawLinearGradient(c, grad, CGPointMake(0, 0), CGPointMake(0, specH), 0);
        CGGradientRelease(grad);
        CGColorSpaceRelease(rgb);
        CGContextRestoreGState(c);
        CGContextAddPath(c, path);
        [rgba(0.85, 0.93, 1.0) setStroke];
        CGContextStrokePath(c);
        CGPathRelease(path);
    }

    // peak hold: a thin line above the trace
    if (live && d.peak && m.peak) {
        for (int i = 0; i < BINS; ++i) {
            const CGFloat x = (i + 0.5) * (w / BINS), y = fy((*m.peak)[size_t(i)]);
            if (i == 0)
                CGContextMoveToPoint(c, x, y);
            else
                CGContextAddLineToPoint(c, x, y);
        }
        [rgba(1.0, 0.78, 0.3, 0.55) setStroke];
        CGContextStrokePath(c);
    }

    // waterfall: the model's pixels (0x00RRGGBB, newest row first), stretched to fit
    const CGFloat wfH = h - wfY;
    if (wfH > 4) {
        const std::vector<uint32_t> &wf = m.waterfall();
        CGDataProviderRef data = CGDataProviderCreateWithData(nullptr, wf.data(), wf.size() * sizeof(uint32_t), nullptr);
        CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
        CGImageRef image = CGImageCreate(BINS, WF_ROWS, 8, 32, BINS * sizeof(uint32_t), rgb,
                                         kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst, data,
                                         nullptr, true, kCGRenderingIntentDefault);
        CGContextSaveGState(c);
        CGContextSetInterpolationQuality(c, kCGInterpolationLow);
        CGContextTranslateCTM(c, 0, wfY + wfH);    // images are drawn bottom-up
        CGContextScaleCTM(c, 1, -1);
        CGContextDrawImage(c, CGRectMake(0, 0, w, wfH), image);
        CGContextRestoreGState(c);
        CGImageRelease(image);
        CGColorSpaceRelease(rgb);
        CGDataProviderRelease(data);
    }

    // the other VFO: a dashed passband and marker, red when it is the transmit frequency
    const double other = double(std::clamp<int64_t>(d.other_freq - d.freq + d.offset, -10'000'000, 10'000'000));
    if (std::fabs(other) < rate / 2) {
        const double r = d.split ? 1.0 : 0.55, g = d.split ? 0.45 : 0.75, b = d.split ? 0.3 : 1.0;
        const CGFloat o0 = fx(other + d.other_lo), o1 = fx(other + d.other_hi);
        const CGFloat dash[] = {4, 3};
        CGContextSaveGState(c);
        CGContextSetLineDash(c, 0, dash, 2);
        [rgba(r, g, b, d.split ? 0.12 : 0.06) setFill];
        CGContextFillRect(c, CGRectMake(o0, 0, std::max<CGFloat>(2, o1 - o0), specH));
        [rgba(r, g, b, 0.75) setStroke];
        CGContextStrokeRect(c, CGRectMake(px(o0), 0.5, std::max<CGFloat>(2, std::round(o1 - o0)), specH - 1));
        const CGFloat ox = px(fx(other));
        [rgba(r, g, b, 0.5) setStroke];
        line(c, ox, wfY, ox, h);
        CGContextStrokePath(c);
        CGContextRestoreGState(c);
        NSString *label = [NSString stringWithFormat:@"%s%s", d.split ? "TX " : "", d.cur ? "A" : "B"];
        text(label, ox, specH - 4, mono(10), rgba(r, g, b, 0.95), 0.5);
    }

    // tuned frequency marker
    const CGFloat cx = px(fx(mark));
    [rgba(1.0, 0.3, 0.25, 0.95) setStroke];
    line(c, cx, 0, cx, specH);
    CGContextStrokePath(c);
    [rgba(1.0, 0.3, 0.25, 0.35) setStroke];
    line(c, cx, wfY, cx, h);
    CGContextStrokePath(c);

    // CW: the zero-beat marker, dashed, with the pitch a signal there makes
    if (d.mode == Mode::CW) {
        const CGFloat dash[] = {3, 3};
        CGContextSaveGState(c);
        CGContextSetLineDash(c, 0, dash, 2);
        [rgba(1.0, 0.82, 0.35, 0.9) setStroke];
        line(c, cx, HANDLE_H, cx, specH);
        line(c, cx, wfY, cx, h);
        CGContextStrokePath(c);
        CGContextRestoreGState(c);
        UIFont *font = mono(10);
        NSString *pitch = [NSString stringWithFormat:@"%d Hz", d.pitch];
        const CGFloat right = std::max(x1, cx) + 4;    // beside the passband, else its left
        const CGFloat pw = advance(pitch, font);
        const CGFloat tx = right + pw < w - 2 ? right : std::min(x0, cx) - 4 - pw;
        [rgba(0, 0, 0, 0.55) setFill];
        CGContextFillRect(c, CGRectMake(tx - 2, HANDLE_H + 2, pw + 4, 14));
        text(pitch, tx, HANDLE_H + 13, font, rgba(1.0, 0.82, 0.35, 0.95));
    }

    [self drawSpots:c width:w spectrumHeight:specH];

    if (!live)
        text(ns(core->scope_message), w / 2, specH / 2, mono(15), rgba(0.7, 0.76, 0.84, 0.8), 0.5);
}

/// Spots: a flag with the callsign along the top of the spectrum, in up to
/// three rows so neighbours do not cover each other, on a faint pole down to
/// the frequency. Spots that do not fit get the pole only.
- (void)drawSpots:(CGContextRef)c width:(CGFloat)w spectrumHeight:(CGFloat)specH
{
    _flags.clear();
    const IOSPanel *core = _panel.core;
    const std::vector<ScopeSpot> &spots = core->flags;
    if (spots.empty())
        return;
    const ScopeModel &m = core->scope;
    const double lo = double(m.center) - m.rate / 2.0, hi = double(m.center) + m.rate / 2.0;
    std::vector<size_t> order;
    for (size_t i = 0; i < spots.size(); ++i)
        if (lo <= spots[i].freq && spots[i].freq <= hi)
            order.push_back(i);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return spots[a].freq < spots[b].freq; });
    constexpr int ROWS = 3;
    constexpr CGFloat FLAG_H = 16;
    CGFloat rowEnd[ROWS];
    std::fill(std::begin(rowEnd), std::end(rowEnd), -1e9);
    UIFont *font = mono(10);
    for (size_t i : order) {
        const ScopeSpot &sp = spots[i];
        const CGFloat x = std::round((sp.freq - double(m.center)) / m.rate * w + w / 2.0) + 0.5;
        NSString *call = ns(sp.call);
        const CGFloat tw = advance(call, font) + 8;
        const double r = sp.pota ? 0.3 : 1.0, g = sp.pota ? 0.88 : 0.68, b = sp.pota ? 0.5 : 0.25;
        int row = -1;
        for (int k = 0; k < ROWS && row < 0; ++k)
            if (x > rowEnd[k] + 2 && x + tw < w)
                row = k;
        const CGFloat y0 = HANDLE_H + 3 + (row < 0 ? 0 : row) * (FLAG_H + 2);
        [rgba(r, g, b, 0.35) setStroke];
        line(c, x, row < 0 ? HANDLE_H + 3 : y0 + FLAG_H, x, specH);
        CGContextStrokePath(c);
        if (row < 0)
            continue;
        rowEnd[row] = x + tw;
        const CGRect box = CGRectMake(x, y0, tw, FLAG_H);
        [rgba(r * 0.25, g * 0.25, b * 0.25, 0.9) setFill];
        CGContextFillRect(c, box);
        [rgba(r, g, b, 0.85) setStroke];
        CGContextStrokeRect(c, box);
        text(call, x + 4, y0 + FLAG_H - 4, font, rgba(r, g, b));
        _flags.push_back({box, i});
    }
}

@end
