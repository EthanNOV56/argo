import std;
import argo.build.pkg_config;
import argo.build.xrepo;
import argo.build.script;
import argo.build.catalog;
import argo.build.workspace;
import argo.cas;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 32 * 1024) {
        return 0;
    }
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    (void)argo::build::parse_pkg_config_tokens(input);
    (void)argo::build::parse_xrepo_flags(input);
    (void)argo::build::parse_build_script_directives(input, "/fuzz_pkg");
    (void)argo::build::select_best_git_tag_from_ls_remote(input, "");
    (void)argo::cas::parse_makefile_depfile(input);

    // Split input in half to fuzz glob matching (pattern vs text).
    const std::size_t mid = size / 2;
    (void)argo::build::match_glob(input.substr(0, mid), input.substr(mid));
    return 0;
}
