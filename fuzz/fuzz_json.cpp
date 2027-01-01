import std;
import argo.json;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 64 * 1024) {
        return 0;
    }
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    auto parsed = argo::json::parse_json(input);
    if (parsed) {
        const auto compact = argo::json::serialize_json(*parsed, false);
        const auto pretty = argo::json::serialize_json(*parsed, true);
        auto reparsed = argo::json::parse_json(compact);
        if (!reparsed) {
            // Serializer emitted invalid JSON!
            std::abort();
        }
        auto reparsed_pretty = argo::json::parse_json(pretty);
        if (!reparsed_pretty) {
            std::abort();
        }
    }
    return 0;
}
