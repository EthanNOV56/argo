import std;
import argo.scanner;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 64 * 1024) {
        return 0;
    }
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    const auto deps = argo::scanner::scan_module_deps(input);
    (void)deps.imports.size();
    (void)deps.has_conditional_import;
    return 0;
}
