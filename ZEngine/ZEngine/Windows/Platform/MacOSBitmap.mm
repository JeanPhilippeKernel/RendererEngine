#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/QuartzCore.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Windows/Platform/MacOSBitmap.h>
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <cassert>
#include <limits>
#include <new>
#include <utility>

using ZEngine::Core::Containers::FixedArray;
using ZEngine::Helpers::Ref;
using ZEngine::Helpers::RefCounted;
using ZEngine::Helpers::Scope;

namespace ZEngine::Windows
{
    struct MacOSBitmap::Storage : RefCounted
    {
        struct Slot
        {
            std::atomic<bool> Held{false};
            Scope<uint8_t[]> Bytes{};
            size_t Capacity = 0;
        };

        struct ImageLease
        {
            Ref<Storage> Owner{};
            Slot* Buffer = nullptr;

            ~ImageLease()
            {
                Buffer->Held.store(false, std::memory_order_release);
            }
        };

        ~Storage() override
        {
            if (ColorSpace)
            {
                CGColorSpaceRelease(ColorSpace);
            }
        }

        // Core Animation can retain the current and previous image across
        // transactions. Allow one additional image ready to publish.
        FixedArray<Slot, 3> Slots = {};
        CGColorSpaceRef ColorSpace = nullptr;
    };

    MacOSBitmap::MacOSBitmap() noexcept = default;

    MacOSBitmap::~MacOSBitmap()
    {
        assert(!m_window && "MacOSBitmap must be reset before the window is destroyed");
    }

    bool MacOSBitmap::Initialize(GLFWwindow* window)
    {
        if (!window)
        {
            return false;
        }

        NSWindow* native = glfwGetCocoaWindow(window);
        if (!native)
        {
            return false;
        }
        m_storage = new (std::nothrow) Storage{};
        if (!m_storage)
        {
            return false;
        }
        m_storage->ColorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        if (!m_storage->ColorSpace)
        {
            m_storage.reset();
            return false;
        }
        m_window = native;
        return true;
    }

    bool MacOSBitmap::CanQueue() const
    {
        for (const auto& slot : m_storage->Slots)
        {
            if (!slot.Held.load(std::memory_order_acquire))
            {
                return true;
            }
        }
        return false;
    }

    bool MacOSBitmap::Queue(const uint8_t* pixels, uint32_t width, uint32_t height)
    {
        const uint64_t stride = uint64_t{width} * 4;
        if (!pixels || !width || !height || stride > std::numeric_limits<size_t>::max() / height)
        {
            return false;
        }
        const auto size = static_cast<size_t>(stride * height);
        for (auto& slot : m_storage->Slots)
        {
            if (slot.Held.load(std::memory_order_acquire))
            {
                continue;
            }
            if (slot.Capacity < size)
            {
                auto allocation = Scope<uint8_t[]>(new (std::nothrow) uint8_t[size]);
                if (!allocation)
                {
                    return false;
                }
                slot.Bytes = std::move(allocation);
                slot.Capacity = size;
            }
            if (Helpers::secure_memcpy(slot.Bytes.get(), slot.Capacity, pixels, size) != Helpers::MEMORY_OP_SUCCESS)
            {
                return false;
            }

            auto* lease = new (std::nothrow) Storage::ImageLease{m_storage, &slot};
            if (!lease)
            {
                return false;
            }
            slot.Held.store(true, std::memory_order_relaxed);
            const auto provider = CGDataProviderCreateWithData(lease, slot.Bytes.get(), size, [](void* info, const void*, size_t) {
                delete static_cast<Storage::ImageLease*>(info);
            });
            if (!provider)
            {
                delete lease;
                return false;
            }
            const auto image = CGImageCreate(width, height, 8, 32, static_cast<size_t>(stride), m_storage->ColorSpace,
                                             kCGBitmapByteOrder32Little | static_cast<CGBitmapInfo>(kCGImageAlphaNoneSkipFirst),
                                             provider, nullptr, false, kCGRenderingIntentDefault);
            CGDataProviderRelease(provider);
            if (!image)
            {
                return false;
            }

            CGImageRelease(static_cast<CGImageRef>(m_pending.exchange(image, std::memory_order_acq_rel)));
            return true;
        }
        return true;
    }

    void MacOSBitmap::PresentPending(uint32_t width, uint32_t height)
    {
        @autoreleasepool
        {
            const auto image = static_cast<CGImageRef>(m_pending.exchange(nullptr, std::memory_order_acq_rel));
            if (!image)
            {
                return;
            }

            if (CGImageGetWidth(image) == width && CGImageGetHeight(image) == height)
            {
                auto* window = static_cast<NSWindow*>(m_window);
                CALayer* parent = window.contentView.layer;
                if (parent)
                {
                    [CATransaction begin];
                    [CATransaction setDisableActions:YES];
                    auto* layer = static_cast<CALayer*>(m_layer);
                    if (!layer)
                    {
                        layer = [[CALayer alloc] init];
                        layer.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
                        layer.opaque = YES;
                        [parent addSublayer:layer];
                        m_layer = layer;
                    }
                    layer.frame = parent.bounds;
                    layer.contentsScale = window.backingScaleFactor;
                    layer.contents = (__bridge id) image;
                    [CATransaction commit];
                }
            }
            CGImageRelease(image);
        }
    }

    void MacOSBitmap::Reset()
    {
        CGImageRelease(static_cast<CGImageRef>(m_pending.exchange(nullptr, std::memory_order_acq_rel)));
        auto* layer = static_cast<CALayer*>(m_layer);
        if (layer)
        {
            [CATransaction begin];
            [CATransaction setDisableActions:YES];
            layer.contents = nil;
            [layer removeFromSuperlayer];
            [CATransaction commit];
            [layer release];
            m_layer = nullptr;
        }
        m_storage.reset();
        m_window = nullptr;
    }
}
