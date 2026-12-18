#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#include <ZEngine/Windows/Platform/NativeLiveResize.h>

using ZEngine::Windows::LiveResizeCallback;

@interface ZEngineLiveResizeTarget : NSObject
{
@public
    NSWindow* Window;
    LiveResizeCallback Callback;
    void* Context;
}
- (void)tick:(NSTimer*)timer;
@end

@implementation ZEngineLiveResizeTarget
- (void)tick:(NSTimer*)timer
{
    (void) timer;
    if (Window.inLiveResize)
    {
        Callback(Context);
    }
}
@end

namespace ZEngine::Windows
{
    void SetNativeLiveResizeCallback(void* native_window, LiveResizeCallback callback, void* context)
    {
        auto* window = static_cast<NSWindow*>(native_window);
        static char association;
        auto* previous = static_cast<NSTimer*>(objc_getAssociatedObject(window, &association));
        if (previous)
        {
            [previous invalidate];
            objc_setAssociatedObject(window, &association, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        }
        if (!callback)
        {
            return;
        }

        auto* target = [[ZEngineLiveResizeTarget alloc] init];
        target->Window = window;
        target->Callback = callback;
        target->Context = context;
        NSTimer* timer = [NSTimer timerWithTimeInterval:1.0 / 30.0 target:target selector:@selector(tick:) userInfo:nil repeats:YES];
        objc_setAssociatedObject(window, &association, timer, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [[NSRunLoop mainRunLoop] addTimer:timer forMode:NSEventTrackingRunLoopMode];
        [target release];
    }
}
