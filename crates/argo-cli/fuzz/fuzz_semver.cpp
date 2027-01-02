import std;
import argo.semver;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 4096) {
        return 0;
    }
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    auto ver = argo::semver::parse_version(input);
    if (ver) {
        const auto s = argo::semver::to_string(*ver);
        auto reparsed = argo::semver::parse_version(s);
        if (!reparsed || *reparsed != *ver) {
            std::abort();
        }
    }

    auto req = argo::semver::parse_version_req(input);
    if (req && ver) {
        (void)req->matches(*ver);
    }
    return 0;
}
