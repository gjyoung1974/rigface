// The spectrum scope and waterfall, drawn with Core Graphics from the same
// data the desktop's cairo widget draws (ScopeModel).
//
// Touch: tap to tune (in CW, onto the signal), drag to pan, drag a passband
// edge to set the filter width or the strip along its top to shift it
// (double-tap the strip to restore the preset), tap a spot's flag to tune to
// it, press and hold to put the other VFO (the transmit frequency in split)
// there.
#import <UIKit/UIKit.h>

@class RFPanel;

NS_ASSUME_NONNULL_BEGIN

@interface RFScopeView : UIView
- (instancetype)initWithPanel:(RFPanel *)panel;
@end

NS_ASSUME_NONNULL_END
