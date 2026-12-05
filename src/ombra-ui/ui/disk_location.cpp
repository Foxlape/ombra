#include "ombra-ui/ui/disk_location.h"

#include "ombra-ui/ui/widget.h"  // FormatMemory
#include "ombra/i18n.h"

namespace ombra_ui {

std::wstring DiskLocation::Caption() const {
    // Each sentence whole, with and without its drive, so a translation can order it.
    const bool on = !drive.empty();
    std::wstring body;
    if (free_bytes < 0.0) {
        body = on ? ombra::TrF(L"Free space unknown on {0}", {drive}) : std::wstring(ombra::Tr(L"Free space unknown"));
    } else if (file_bytes < 0.0) {
        body = on ? ombra::TrF(L"{0} free on {1}", {FormatMemory(free_bytes), drive})
                  : ombra::TrF(L"{0} free", {FormatMemory(free_bytes)});
    } else if (!Fits()) {
        body = on ? ombra::TrF(L"Needs {0}, only {1} free on {2}", {FormatMemory(file_bytes), FormatMemory(AvailableBytes()), drive})
                  : ombra::TrF(L"Needs {0}, only {1} free", {FormatMemory(file_bytes), FormatMemory(AvailableBytes())});
    } else {
        body = on ? ombra::TrF(L"Buffer file {0} · {1} free on {2}", {FormatMemory(file_bytes), FormatMemory(free_bytes), drive})
                  : ombra::TrF(L"Buffer file {0} · {1} free", {FormatMemory(file_bytes), FormatMemory(free_bytes)});
    }
    return is_default ? ombra::TrF(L"Default folder · {0}", {body}) : body;
}

}  // namespace ombra_ui
