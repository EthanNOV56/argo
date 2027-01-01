import std;
import argo.manifest;
import argo.lockfile;
import argo.global_config;
import argo.build.catalog;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 64 * 1024) {
        return 0;
    }
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    (void)argo::manifest::parse_manifest(input);
    (void)argo::lockfile::parse_lockfile(input);
    (void)argo::config::parse_global_config(input);
    (void)argo::config::parse_installed_manifest(input);
    (void)argo::build::parse_aliases_toml(input);
    return 0;
}
