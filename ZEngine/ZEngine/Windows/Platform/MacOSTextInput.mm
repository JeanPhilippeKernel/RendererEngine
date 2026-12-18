#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#include <ZEngine/UI/ZUIInput.h>
#include <ZEngine/Windows/Platform/MacOSTextInput.h>
#include <algorithm>
#include <limits>

using ZEngine::UI::ZUIContext;

static int32_t MarkedTextByteOffset(NSString* text, NSUInteger offset)
{
    // AppKit uses UTF-16 positions. A boundary inside a surrogate pair
    // belongs to the preceding character boundary in ZUI's UTF-8 text.
    if (offset && offset < text.length && CFStringIsSurrogateLowCharacter([text characterAtIndex:offset]) &&
        CFStringIsSurrogateHighCharacter([text characterAtIndex:offset - 1]))
    {
        --offset;
    }
    const auto bytes = [[text substringToIndex:offset] lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    return static_cast<int32_t>(std::min(bytes, static_cast<NSUInteger>(std::numeric_limits<int32_t>::max())));
}

@interface ZEngineTextInputView : NSView <NSTextInputClient>
{
    NSTextInputContext* m_input;
    NSString* m_marked;
    NSRange m_selection;
    NSRect m_candidate_rect;
    ZUIContext* m_context;
    uint64_t m_field;
    BOOL m_forward_command;
}
- (void)bindContext:(ZUIContext*)context field:(uint64_t)field;
@end

@implementation ZEngineTextInputView
- (instancetype)init
{
    self = [super initWithFrame:NSZeroRect];
    if (self)
    {
        m_input = [[NSTextInputContext alloc] initWithClient:self];
        m_selection = NSMakeRange(NSNotFound, 0);
    }
    return self;
}

- (void)dealloc
{
    [m_input release];
    [m_marked release];
    [super dealloc];
}

- (BOOL)acceptsFirstResponder
{
    return YES;
}

- (NSTextInputContext*)inputContext
{
    return m_input;
}

- (BOOL)ownsFocusedField
{
    return m_field && ZEngine::UI::ZUIGetTextFieldTarget(m_context).Key == m_field && self.window.isKeyWindow;
}

- (void)bindContext:(ZUIContext*)context field:(uint64_t)field
{
    if (m_context != context || m_field != field || (m_marked.length && !ZEngine::UI::ZUIGetTextFieldTarget(context).HasComposition))
    {
        m_context = nullptr;
        m_field = 0;
        [m_input discardMarkedText];
        [self unmarkText];
        m_context = context;
        m_field = field;

    }
    if (m_field)
    {
        const NSRect rect = [self firstRectForCharacterRange:NSMakeRange(0, 0) actualRange:nullptr];
        if (!NSEqualRects(rect, m_candidate_rect))
        {
            m_candidate_rect = rect;
            [m_input invalidateCharacterCoordinates];
        }
    }
}

- (BOOL)resignFirstResponder
{
    [m_input discardMarkedText];
    [self unmarkText];
    return [super resignFirstResponder];
}

- (void)keyDown:(NSEvent*)event
{
    // GLFW still receives editor shortcuts and ordinary editing commands.
    if (![self ownsFocusedField] || (event.modifierFlags & NSEventModifierFlagCommand))
    {
        if ([self hasMarkedText])
        {
            [m_input discardMarkedText];
            [self unmarkText];
        }
        [self.superview keyDown:event];
        return;
    }

    const BOOL was_composing = [self hasMarkedText];
    m_forward_command = NO;
    const BOOL handled = [m_input handleEvent:event];
    if (!handled || (m_forward_command && !was_composing))
    {
        [self.superview keyDown:event];
    }
}

- (void)keyUp:(NSEvent*)event
{
    [self.superview keyUp:event];
}

- (void)flagsChanged:(NSEvent*)event
{
    [self.superview flagsChanged:event];
}

- (void)doCommandBySelector:(SEL)selector
{
    (void) selector;
    m_forward_command = YES;
}

- (BOOL)hasMarkedText
{
    return m_marked.length > 0;
}

- (NSRange)markedRange
{
    return [self hasMarkedText] ? NSMakeRange(0, m_marked.length) : NSMakeRange(NSNotFound, 0);
}

- (NSRange)selectedRange
{
    return m_selection;
}

- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText
{
    return @[];
}

- (void)setMarkedText:(id)text selectedRange:(NSRange)selection replacementRange:(NSRange)replacement
{
    (void) replacement;
    if (![self ownsFocusedField])
    {
        return;
    }
    NSString* value = [text isKindOfClass:NSAttributedString.class] ? [text string] : text;
    NSString* marked = [value copy];
    [m_marked release];
    m_marked = marked;
    m_selection = NSMakeRange(NSNotFound, 0);
    int32_t cursor_begin = -1, cursor_end = -1;
    if (selection.location <= m_marked.length)
    {
        m_selection = NSMakeRange(selection.location, std::min(selection.length, m_marked.length - selection.location));
        cursor_begin = MarkedTextByteOffset(m_marked, m_selection.location);
        cursor_end = MarkedTextByteOffset(m_marked, NSMaxRange(m_selection));
    }
    cstring utf8 = m_marked.UTF8String;
    ZEngine::UI::ZUISetTextComposition(m_context, m_field, utf8 ? std::string_view(utf8) : std::string_view{}, cursor_begin, cursor_end);
}

- (void)unmarkText
{
    [m_marked release];
    m_marked = nil;
    m_selection = NSMakeRange(NSNotFound, 0);
    ZEngine::UI::ZUISetTextComposition(m_context, m_field, {});
}

- (void)insertText:(id)text replacementRange:(NSRange)replacement
{
    (void) replacement;
    if ([self ownsFocusedField])
    {
        NSString* value = [text isKindOfClass:NSAttributedString.class] ? [text string] : text;
        if (cstring utf8 = value.UTF8String)
        {
            ZEngine::UI::ZUIFeedText(m_context, std::string_view(utf8));
        }
    }
    [self unmarkText];
}

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actual
{
    const NSRange found = NSIntersectionRange(range, NSMakeRange(0, m_marked.length));
    if (actual)
    {
        *actual = found;
    }
    if (!found.length)
    {
        return nil;
    }
    return [[[NSAttributedString alloc] initWithString:[m_marked substringWithRange:found]] autorelease];
}

- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actual
{
    if (actual)
    {
        *actual = NSIntersectionRange(range, NSMakeRange(0, m_marked.length));
    }
    if (!m_context || !self.window)
    {
        return NSZeroRect;
    }
    NSView* content = self.superview;
    const auto target = ZEngine::UI::ZUIGetTextFieldTarget(m_context);
    const NSRect local = NSMakeRect(target.X, content.bounds.size.height - target.Y - target.Height, 1.0, target.Height);
    return [self.window convertRectToScreen:[content convertRect:local toView:nil]];
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point
{
    (void) point;
    return NSNotFound;
}
@end

namespace ZEngine::Windows
{
    void UpdateMacOSTextInput(void* native_window, UI::ZUIContext* context)
    {
        NSWindow* window = (__bridge NSWindow*)native_window;
        if (!window)
        {
            return;
        }

        static char association;
        auto* view = static_cast<ZEngineTextInputView*>(objc_getAssociatedObject(window, &association));
        const auto target = UI::ZUIGetTextFieldTarget(context);
        if (target.Key && window.isKeyWindow)
        {
            if (!view)
            {
                view = [[ZEngineTextInputView alloc] init];
                [window.contentView addSubview:view];
                objc_setAssociatedObject(window, &association, view, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                [view release];
            }
            [view bindContext:context field:target.Key];
            if (window.firstResponder != view)
            {
                [window makeFirstResponder:view];
            }
        }
        else if (view)
        {
            if (context)
            {
                UI::ZUISetTextComposition(context, 0, {});
            }
            [view bindContext:nullptr field:0];
            if (window.firstResponder == view)
            {
                [window makeFirstResponder:window.contentView];
            }
            if (!context)
            {
                [view removeFromSuperview];
                objc_setAssociatedObject(window, &association, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
            }
        }
    }
}
