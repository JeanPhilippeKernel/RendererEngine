#pragma once

namespace ZEngine::UI
{
    struct ZUIContext;
}

namespace ZEngine::Windows
{
    void UpdateMacOSTextInput(void* native_window, UI::ZUIContext* context);
}
