#include "ombra-ui/ui/disk_location.h"

#include "ombra-ui/ui/widget.h"  // FormatMemory
#include "ombra/i18n.h"

namespace ombra_ui {

std::wstring DiskLocation::Caption() const {
    using ombra::TrF;
    const bool on = !drive.empty();
    std::wstring s;
    if (free_bytes < 0.0)
        s = on ? TrF(L"Free space unknown on {0}", {drive}) : std::wstring(ombra::Tr(L"Free space unknown"));
    else if (file_bytes < 0.0)
        s = on ? TrF(L"{0} free on {1}", {FormatMemory(free_bytes), drive}) : TrF(L"{0} free", {FormatMemory(free_bytes)});
    else if (!Fits())
        s = on ? TrF(L"Needs {0}, only {1} free on {2}", {FormatMemory(file_bytes), FormatMemory(AvailableBytes()), drive})
               : TrF(L"Needs {0}, only {1} free", {FormatMemory(file_bytes), FormatMemory(AvailableBytes())});
    else
        s = on ? TrF(L"Buffer file {0} · {1} free on {2}", {FormatMemory(file_bytes), FormatMemory(free_bytes), drive})
               : TrF(L"Buffer file {0} · {1} free", {FormatMemory(file_bytes), FormatMemory(free_bytes)});
    return is_default ? TrF(L"Default folder · {0}", {s}) : s;
}

}  // namespace ombra_ui
