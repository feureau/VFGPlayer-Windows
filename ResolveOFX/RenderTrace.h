#pragma once
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <string>

// One record per render, including early returns. Never let logging errors
// propagate into Resolve. No media paths, frame pixels or project names.
class RenderTrace {
    std::ostringstream record;
public:
    RenderTrace() { record.precision(15); }
    bool enabled = false;

    template<class T> RenderTrace& operator<<(const T& value) {
        if (enabled) record << value;
        return *this;
    }

    ~RenderTrace() noexcept {
        if (!enabled) return;
        try {
            static std::mutex writer;
            std::lock_guard<std::mutex> lock(writer);
            wchar_t root[32768];
            size_t size = 0;
            if (_wgetenv_s(&size, root, 32768, L"LOCALAPPDATA") || !size) return;
            const auto path = std::wstring(root) + L"\\MaxineVFG-trace.log";
            auto line = record.str();
            line += '\n';
            FILE* file = nullptr;
            if (_wfopen_s(&file, path.c_str(), L"ab")) return;
            if (!_fseeki64(file, 0, SEEK_END) && _ftelli64(file) >= 8 * 1024 * 1024) {
                fclose(file);
                const auto old = path + L".previous";
                _wremove(old.c_str());
                if (_wrename(path.c_str(), old.c_str()) || _wfopen_s(&file, path.c_str(), L"ab")) return;
            }
            fwrite(line.data(), 1, line.size(), file);
            fclose(file);
        } catch (...) {}
    }
};
