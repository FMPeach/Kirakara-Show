#include "../apps/show_host/show_host_api.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

int main() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("kirakara-diagnostic-" + std::to_string(GetCurrentProcessId()));
    const auto dir = root / "Kirakara" / "CastDiagnostics";
    if (!fs::create_directory(root)) return 1;
    fs::create_directories(dir);
    SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
    auto host = show_host_create();
    if (!host) return 2;
    unsigned id{};
    auto journal = [&] {
        wchar_t file[32];
        std::swprintf(file, 32, L"%016X.show", id);
        std::ifstream input(dir / file);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    auto stop_error = [&] {
        show_host_set_cast_operation(host, ++id);
        SetEnvironmentVariableA("KIRAKARA_CAST_TEST_FAILURE", "stop");
        const bool failed = !show_host_try_stop_cast_stream(host);
        SetEnvironmentVariableA("KIRAKARA_CAST_TEST_FAILURE", nullptr);
        return failed && show_host_try_stop_cast_stream(host)
            && journal().find("host|stop|exception") != std::string::npos;
    };
    auto attempt = [&](const char* fault, bool starts, const char* record) {
        SetEnvironmentVariableA("KIRAKARA_CAST_TEST_FAILURE", fault);
        show_host_set_cast_operation(host, ++id);
        if (!show_host_try_stop_cast_stream(host)) return false;
        const bool started = show_host_start_cast_stream(host, 0);
        const bool lost = fault && std::strcmp(fault, "running") == 0;
        if (starts && started) {
            for (unsigned i = 0; i < 250 && show_host_get_cast_stream_port(host); ++i) {
                Sleep(20);
                if (!lost && i >= 20) break;
            }
        }
        const auto port = show_host_get_cast_stream_port(host);
        show_host_stop_cast_stream(host);
        const auto log = journal();
        std::printf("%s started=%d listening=%d\n%s", fault ? fault : "restart",
            int(started), int(port != 0), log.c_str());
        return started == starts && (port != 0) == (starts && !lost)
            && !show_host_get_cast_stream_port(host) && log.find(record) != std::string::npos;
    };
    const bool ok = stop_error()
        && attempt("prepare", false, "host|start|exception")
        && journal().find("host|rollback|ok") != std::string::npos
        && attempt("listen", false, "http|listen|fail")
        && attempt("h264", false, "h264|thread|exception")
        && attempt("aac", false, "aac|thread|exception")
        && attempt("running", true, "aac|thread|exception")
        && attempt(nullptr, true, "h264|output|ok")
        && attempt("readback", true, "h264|output|ok")
        && attempt("software", true, "h264|output|ok");
    show_host_destroy(host);
    fs::remove_all(root);
    return ok ? 0 : 3;
}
