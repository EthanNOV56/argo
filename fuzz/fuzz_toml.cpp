import std;
import argo.toml;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // Cap per-input size to avoid OOM from gigabyte fuzz mutations.
    if (size > 64 * 1024) {
        return 0;
    }
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    auto doc = argo::toml::parse(input);
    if (doc) {
        (void)doc->get_table("package");
        (void)doc->get_table("dependencies");
        (void)doc->get_table_array("bin");
    }

    if (auto editor = argo::toml::Editor::parse(input)) {
        editor->set_entry("dependencies", "fuzz-dep", "\"^1.0\"");
        (void)editor->remove_entry("dependencies", "fuzz-dep");
        const auto rendered = editor->render();
        (void)argo::toml::parse(rendered);
    }
    return 0;
}
