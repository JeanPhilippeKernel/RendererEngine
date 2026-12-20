#pragma once

namespace ZEngine::UI
{
    struct ZUIContext;
}

namespace ZEngine::Windows
{
    void UpdateWin32TextInput(void* native_window, UI::ZUIContext* context);
}
