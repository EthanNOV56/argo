import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.process;
import argo.build.workspace;
import argo.build.metadata;

namespace {

using argo::json::JsonValue;

class NoopProcessRunner final : public argo::process::ProcessRunner {
  public:
    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec&) override {
        return std::unexpected("unexpected subprocess invocation during local metadata test");
    }
};

void write_file_checked(argo::test::Context& ctx, const std::filesystem::path& path,
                        std::string_view content) {
    ctx.expect(argo::fs::create_directories(path.parent_path()).has_value(), "mkdir parent");
    ctx.expect(argo::fs::write_text_file(path, content).has_value(), "write test file");
}

[[nodiscard]] const JsonValue* find_by_string_field(const JsonValue::Array& arr,
                                                    std::string_view field,
                                                    std::string_view expected) {
    for (const auto& item : arr) {
        if (const auto* f = item.find(field)) {
            if (const auto* s = f->as_string(); s != nullptr && *s == expected) {
                return &item;
            }
        }
    }
    return nullptr;
}

[[nodiscard]] bool field_eq_string(const JsonValue& obj, std::string_view field,
                                   std::string_view expected) {
    const auto* val = obj.find(field);
    if (val == nullptr) {
        return false;
    }
    const auto* s = val->as_string();
    return s != nullptr && *s == expected;
}

[[nodiscard]] bool array_contains_string(const JsonValue* arr_val, std::string_view expected) {
    if (arr_val == nullptr) {
        return false;
    }
    const auto* arr = arr_val->as_array();
    if (arr == nullptr) {
        return false;
    }
    for (const auto& elem : *arr) {
        if (const auto* s = elem.as_string(); s != nullptr && *s == expected) {
            return true;
        }
    }
    return false;
}

} // namespace

int main() {
    argo::test::Context ctx;
    NoopProcessRunner runner;

    // 1. Deterministic package ID formatting
    {
        ctx.expect_eq(
            argo::build::make_package_id("my-pkg", "0.1.0", "", "/abs/dir"),
            std::string("my-pkg 0.1.0 (path+/abs/dir)"),
            "path package ID");
        ctx.expect_eq(
            argo::build::make_package_id("foo", "1.2.3", "git+https://example.com/foo.git#abc123",
                                         "/unused"),
            std::string("foo 1.2.3 (git+https://example.com/foo.git#abc123)"),
            "git package ID");
        ctx.expect_eq(
            argo::build::make_package_id("bar", "2.0.0", "registry+https://index.example.com",
                                         "/unused"),
            std::string("bar 2.0.0 (registry+https://index.example.com)"),
            "registry package ID");
    }

    // 2. Standalone package metadata (`--no-deps`, full resolve, targets, build, invalid version)
    {
        auto tmp = argo::test::TempDir::create("metadata_standalone");
        ctx.expect(tmp.has_value(), "TempDir created for standalone metadata test");
        if (tmp) {
            const auto proj = tmp->path() / "solo-app";
            write_file_checked(ctx, proj / "Argo.toml",
                               "[package]\n"
                               "name = \"solo-app\"\n"
                               "version = \"0.3.0\"\n"
                               "edition = \"23\"\n"
                               "description = \"Standalone metadata fixture\"\n"
                               "license = \"MIT\"\n"
                               "\n"
                               "[lib]\n"
                               "crate-type = [\"lib\", \"staticlib\"]\n"
                               "\n"
                               "[features]\n"
                               "default = [\"fast\"]\n"
                               "fast = []\n"
                               "extra = []\n"
                               "\n"
                               "[build]\n"
                               "include_dirs = [\"include\"]\n"
                               "defines = [\"SOLO_ENABLE=1\"]\n"
                               "pkg_config = [\"zlib\"]\n"
                               "pkg_config_paths = [\"/opt/pc\"]\n"
                               "xrepo = [\"fmt\"]\n"
                               "link_dirs = [\"/opt/lib\"]\n"
                               "links = [\"m\"]\n"
                               "link_flags = [\"-Wl,--as-needed\"]\n"
                               "rpath = true\n");

            write_file_checked(ctx, proj / "src/lib.cppm",
                               "export module solo;\nexport int val() { return 42; }\n");
            write_file_checked(ctx, proj / "src/main.cpp", "int main() { return 0; }\n");
            write_file_checked(ctx, proj / "src/bin/helper.cpp", "int main() { return 0; }\n");
            write_file_checked(ctx, proj / "examples/demo.cpp", "int main() { return 0; }\n");
            write_file_checked(ctx, proj / "tests/basic_test.cpp", "int main() { return 0; }\n");
            write_file_checked(ctx, proj / "benches/perf.cpp", "int main() { return 0; }\n");
            write_file_checked(ctx, proj / "fuzz/fuzz_input.cpp",
                               "extern \"C\" int LLVMFuzzerTestOneInput() { return 0; }\n");

            const auto ws = argo::build::load_workspace(proj);
            ctx.expect(ws.has_value(), "load_workspace succeeds for standalone package");
            if (ws) {
                const std::string expected_id =
                    argo::build::make_package_id("solo-app", "0.3.0", "", ws->root_dir);

                // 2a. Invalid format_version returns error
                {
                    argo::build::MetadataOptions bad_opts;
                    bad_opts.format_version = 99;
                    const auto bad_res =
                        argo::build::collect_workspace_metadata(*ws, bad_opts, runner);
                    ctx.expect(!bad_res.has_value(), "format_version=99 returns error");
                    const auto bad_fmt =
                        argo::build::format_workspace_metadata_json(*ws, bad_opts, runner);
                    ctx.expect(!bad_fmt.has_value(), "format_workspace_metadata_json rejects 99");
                }

                // 2b. `--no-deps` mode
                {
                    argo::build::MetadataOptions opts;
                    opts.format_version = 1;
                    opts.no_deps = true;

                    const auto meta = argo::build::collect_workspace_metadata(*ws, opts, runner);
                    ctx.expect(meta.has_value(), "standalone --no-deps metadata succeeds");
                    if (meta) {
                        const auto* fv = meta->find("format_version");
                        ctx.expect(fv != nullptr && fv->as_int() != nullptr && *fv->as_int() == 1,
                                   "format_version == 1");
                        const auto* ws_root = meta->find("workspace_root");
                        ctx.expect(ws_root != nullptr && ws_root->as_string() != nullptr &&
                                       *ws_root->as_string() == ws->root_dir.string(),
                                   "workspace_root matches");
                        const auto* target_dir = meta->find("target_directory");
                        ctx.expect(target_dir != nullptr && target_dir->as_string() != nullptr &&
                                       *target_dir->as_string() == (ws->root_dir / "target").string(),
                                   "target_directory matches");
                        const auto* resolve = meta->find("resolve");
                        ctx.expect(resolve != nullptr && resolve->is_null(),
                                   "resolve is null when no_deps=true");

                        ctx.expect(array_contains_string(meta->find("workspace_members"),
                                                         expected_id),
                                   "workspace_members contains solo-app ID");
                        ctx.expect(array_contains_string(meta->find("workspace_default_members"),
                                                         expected_id),
                                   "workspace_default_members contains solo-app ID");

                        const auto* pkgs = meta->find("packages");
                        ctx.expect(pkgs != nullptr && pkgs->as_array() != nullptr &&
                                       pkgs->as_array()->size() == 1,
                                   "packages has 1 package");
                        if (pkgs != nullptr && pkgs->as_array() != nullptr &&
                            pkgs->as_array()->size() == 1) {
                            const auto& pkg = (*pkgs->as_array())[0];
                            ctx.expect(field_eq_string(pkg, "name", "solo-app"), "package name");
                            ctx.expect(field_eq_string(pkg, "version", "0.3.0"), "package version");
                            ctx.expect(field_eq_string(pkg, "id", expected_id), "package id");
                            ctx.expect(field_eq_string(pkg, "edition", "23"), "package edition");
                            ctx.expect(pkg.find("source") != nullptr && pkg.find("source")->is_null(),
                                       "path package source is null");
                            ctx.expect(
                                field_eq_string(pkg, "description", "Standalone metadata fixture"),
                                "package description");
                            ctx.expect(field_eq_string(pkg, "license", "MIT"), "package license");
                            ctx.expect(
                                field_eq_string(pkg, "manifest_path",
                                                (ws->root_dir / "Argo.toml").string()),
                                "package manifest_path");

                            // Targets: lib + bin (main & helper) + example + test + bench + fuzz
                            const auto* targets_val = pkg.find("targets");
                            ctx.expect(targets_val != nullptr && targets_val->as_array() != nullptr,
                                       "targets array present");
                            if (targets_val != nullptr && targets_val->as_array() != nullptr) {
                                const auto& targets = *targets_val->as_array();
                                ctx.expect_eq(targets.size(), std::size_t{7},
                                              "7 discovered targets");

                                bool saw_lib = false;
                                bool saw_main_bin = false;
                                bool saw_helper_bin = false;
                                bool saw_example = false;
                                bool saw_test = false;
                                bool saw_bench = false;
                                bool saw_fuzz = false;

                                for (const auto& t : targets) {
                                    const auto* tname = t.find("name");
                                    const auto* tkind = t.find("kind");
                                    if (tname == nullptr || tname->as_string() == nullptr) {
                                        continue;
                                    }
                                    const std::string& nm = *tname->as_string();
                                    if (nm == "solo-app" && array_contains_string(tkind, "lib") &&
                                        array_contains_string(tkind, "staticlib")) {
                                        saw_lib = true;
                                    } else if (nm == "solo-app" &&
                                               array_contains_string(tkind, "bin")) {
                                        saw_main_bin = true;
                                    } else if (nm == "helper" &&
                                               array_contains_string(tkind, "bin")) {
                                        saw_helper_bin = true;
                                    } else if (nm == "demo" &&
                                               array_contains_string(tkind, "example")) {
                                        saw_example = true;
                                    } else if (nm == "basic_test" &&
                                               array_contains_string(tkind, "test")) {
                                        saw_test = true;
                                    } else if (nm == "perf" &&
                                               array_contains_string(tkind, "bench")) {
                                        saw_bench = true;
                                    } else if (nm == "fuzz_input" &&
                                               array_contains_string(tkind, "fuzz")) {
                                        saw_fuzz = true;
                                    }
                                }

                                ctx.expect(saw_lib, "lib target discovered with crate_types");
                                ctx.expect(saw_main_bin, "main bin target discovered");
                                ctx.expect(saw_helper_bin, "src/bin/helper.cpp bin discovered");
                                ctx.expect(saw_example, "examples/demo.cpp target discovered");
                                ctx.expect(saw_test, "tests/basic_test.cpp target discovered");
                                ctx.expect(saw_bench, "benches/perf.cpp target discovered");
                                ctx.expect(saw_fuzz, "fuzz/fuzz_input.cpp target discovered");
                            }

                            // `[build]` fields
                            const auto* build_val = pkg.find("build");
                            ctx.expect(build_val != nullptr && build_val->is_object(),
                                       "build object present");
                            if (build_val != nullptr) {
                                ctx.expect(array_contains_string(build_val->find("include_dirs"),
                                                                 "include"),
                                           "build.include_dirs");
                                ctx.expect(array_contains_string(build_val->find("defines"),
                                                                 "SOLO_ENABLE=1"),
                                           "build.defines");
                                ctx.expect(array_contains_string(build_val->find("pkg_config"),
                                                                 "zlib"),
                                           "build.pkg_config");
                                ctx.expect(
                                    array_contains_string(build_val->find("pkg_config_paths"),
                                                          "/opt/pc"),
                                    "build.pkg_config_paths");
                                ctx.expect(array_contains_string(build_val->find("xrepo"), "fmt"),
                                           "build.xrepo");
                                ctx.expect(array_contains_string(build_val->find("link_dirs"),
                                                                 "/opt/lib"),
                                           "build.link_dirs");
                                ctx.expect(array_contains_string(build_val->find("links"), "m"),
                                           "build.links");
                                ctx.expect(array_contains_string(build_val->find("link_flags"),
                                                                 "-Wl,--as-needed"),
                                           "build.link_flags");
                                const auto* rpath = build_val->find("rpath");
                                ctx.expect(rpath != nullptr && rpath->as_bool() != nullptr &&
                                               *rpath->as_bool(),
                                           "build.rpath == true");
                            }
                        }
                    }
                }

                // 2c. Full resolve mode + JSON serialization round-trip
                {
                    argo::build::MetadataOptions opts;
                    opts.format_version = 1;
                    opts.no_deps = false;

                    const auto json_text =
                        argo::build::format_workspace_metadata_json(*ws, opts, runner);
                    ctx.expect(json_text.has_value(),
                               "standalone full format_workspace_metadata_json succeeds");
                    ctx.expect(!argo::fs::exists(ws->root_dir / "Argo.lock").value_or(true),
                               "metadata does not write Argo.lock");
                    if (json_text) {
                        const auto parsed = argo::json::parse_json(*json_text);
                        ctx.expect(parsed.has_value(), "formatted metadata JSON parses cleanly");
                        if (parsed) {
                            const auto* resolve = parsed->find("resolve");
                            ctx.expect(resolve != nullptr && resolve->is_object(),
                                       "resolve object present when no_deps=false");
                            if (resolve != nullptr) {
                                const auto* root = resolve->find("root");
                                ctx.expect(root != nullptr && root->as_string() != nullptr &&
                                               *root->as_string() == expected_id,
                                           "standalone resolve.root equals package ID");
                                const auto* nodes = resolve->find("nodes");
                                ctx.expect(nodes != nullptr && nodes->as_array() != nullptr &&
                                               nodes->as_array()->size() == 1,
                                           "standalone resolve.nodes has 1 node");
                                if (nodes != nullptr && nodes->as_array() != nullptr &&
                                    nodes->as_array()->size() == 1) {
                                    const auto& node = (*nodes->as_array())[0];
                                    ctx.expect(field_eq_string(node, "id", expected_id),
                                               "node id matches");
                                    ctx.expect(array_contains_string(node.find("features"),
                                                                     "default"),
                                               "default feature enabled in resolve node");
                                    ctx.expect(array_contains_string(node.find("features"), "fast"),
                                               "fast feature enabled in resolve node");
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 3. Virtual multi-crate workspace (`app` depends on `core` + external path dep `ext-util`)
    {
        auto tmp = argo::test::TempDir::create("metadata_workspace");
        ctx.expect(tmp.has_value(), "TempDir created for virtual workspace metadata test");
        if (tmp) {
            const auto ext_dir = tmp->path() / "ext-util";
            write_file_checked(ctx, ext_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"ext-util\"\n"
                               "version = \"0.5.0\"\n");
            write_file_checked(ctx, ext_dir / "include/ext_util.hpp",
                               "#pragma once\ninline int ext_v() { return 1; }\n");

            const auto ws_root = tmp->path() / "ws";
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/*\"]\n"
                               "default-members = [\"crates/app\"]\n"
                               "\n"
                               "[workspace.package]\n"
                               "version = \"0.2.0\"\n"
                               "edition = \"23\"\n"
                               "\n"
                               "[workspace.dependencies]\n"
                               "core = { path = \"crates/core\" }\n");

            write_file_checked(ctx, ws_root / "crates/core/Argo.toml",
                               "[package]\n"
                               "name = \"core\"\n"
                               "version = { workspace = true }\n"
                               "edition = { workspace = true }\n"
                               "\n"
                               "[features]\n"
                               "simd = []\n");
            write_file_checked(ctx, ws_root / "crates/core/src/lib.cppm",
                               "export module core;\nexport int k() { return 7; }\n");

            write_file_checked(ctx, ws_root / "crates/app/Argo.toml",
                               "[package]\n"
                               "name = \"app\"\n"
                               "version = { workspace = true }\n"
                               "edition = { workspace = true }\n"
                               "\n"
                               "[dependencies]\n"
                               "core = { workspace = true, features = [\"simd\"] }\n"
                               "ext-util = { path = \"../../../ext-util\" }\n");
            write_file_checked(ctx, ws_root / "crates/app/src/main.cpp",
                               "int main() { return 0; }\n");

            const auto ws = argo::build::load_workspace(ws_root);
            ctx.expect(ws.has_value(), "load_workspace succeeds for virtual workspace");
            if (ws) {
                const auto core_dir = ws->root_dir / "crates/core";
                const auto app_dir = ws->root_dir / "crates/app";
                const std::string core_id =
                    argo::build::make_package_id("core", "0.2.0", "", core_dir);
                const std::string app_id =
                    argo::build::make_package_id("app", "0.2.0", "", app_dir);
                std::error_code ec;
                const auto canon_ext = std::filesystem::weakly_canonical(ext_dir, ec);
                const std::string ext_id =
                    argo::build::make_package_id("ext-util", "0.5.0", "", canon_ext);

                // 3a. Full resolve (`no_deps = false`)
                {
                    argo::build::MetadataOptions opts;
                    opts.format_version = 1;
                    opts.no_deps = false;

                    const auto meta = argo::build::collect_workspace_metadata(*ws, opts, runner);
                    ctx.expect(meta.has_value(), "virtual workspace full metadata succeeds");
                    if (meta) {
                        const auto* members = meta->find("workspace_members");
                        ctx.expect(members != nullptr && members->as_array() != nullptr &&
                                       members->as_array()->size() == 2,
                                   "workspace_members has 2 members");
                        ctx.expect(array_contains_string(members, app_id),
                                   "workspace_members includes app");
                        ctx.expect(array_contains_string(members, core_id),
                                   "workspace_members includes core");

                        const auto* def_members = meta->find("workspace_default_members");
                        ctx.expect(def_members != nullptr && def_members->as_array() != nullptr &&
                                       def_members->as_array()->size() == 1,
                                   "workspace_default_members has 1 default member");
                        ctx.expect(array_contains_string(def_members, app_id),
                                   "workspace_default_members is app");

                        const auto* pkgs = meta->find("packages");
                        ctx.expect(pkgs != nullptr && pkgs->as_array() != nullptr &&
                                       pkgs->as_array()->size() == 3,
                                   "packages includes app, core, and ext-util");
                        if (pkgs != nullptr && pkgs->as_array() != nullptr) {
                            const auto* ext_pkg =
                                find_by_string_field(*pkgs->as_array(), "name", "ext-util");
                            ctx.expect(ext_pkg != nullptr, "ext-util package present");
                            if (ext_pkg != nullptr) {
                                const auto* ext_targets = ext_pkg->find("targets");
                                ctx.expect(ext_targets != nullptr &&
                                               ext_targets->as_array() != nullptr &&
                                               ext_targets->as_array()->size() == 1,
                                           "header-only include/ dir discovered as lib target");
                            }
                        }

                        const auto* resolve = meta->find("resolve");
                        ctx.expect(resolve != nullptr && resolve->is_object(),
                                   "resolve object present for virtual workspace");
                        if (resolve != nullptr) {
                            const auto* root = resolve->find("root");
                            ctx.expect(root != nullptr && root->is_null(),
                                       "virtual workspace resolve.root is null");

                            const auto* nodes = resolve->find("nodes");
                            ctx.expect(nodes != nullptr && nodes->as_array() != nullptr &&
                                           nodes->as_array()->size() == 3,
                                       "resolve.nodes has 3 nodes");
                            if (nodes != nullptr && nodes->as_array() != nullptr) {
                                const auto* app_node =
                                    find_by_string_field(*nodes->as_array(), "id", app_id);
                                ctx.expect(app_node != nullptr, "app node found in resolve.nodes");
                                if (app_node != nullptr) {
                                    ctx.expect(array_contains_string(app_node->find("deps"),
                                                                     core_id),
                                               "resolve edge app -> core");
                                    ctx.expect(array_contains_string(app_node->find("deps"),
                                                                     ext_id),
                                               "resolve edge app -> ext-util");
                                }

                                const auto* core_node =
                                    find_by_string_field(*nodes->as_array(), "id", core_id);
                                ctx.expect(core_node != nullptr,
                                           "core node found in resolve.nodes");
                                if (core_node != nullptr) {
                                    ctx.expect(array_contains_string(core_node->find("features"),
                                                                     "simd"),
                                               "core node has simd feature activated by app");
                                }
                            }
                        }
                    }
                }

                // 3b. `--no-deps` mode sets `resolve: null` and emits ONLY workspace members
                {
                    argo::build::MetadataOptions opts;
                    opts.format_version = 1;
                    opts.no_deps = true;

                    const auto meta = argo::build::collect_workspace_metadata(*ws, opts, runner);
                    ctx.expect(meta.has_value(), "virtual workspace --no-deps succeeds");
                    if (meta) {
                        const auto* resolve = meta->find("resolve");
                        ctx.expect(resolve != nullptr && resolve->is_null(),
                                   "virtual workspace --no-deps sets resolve to null");
                        const auto* pkgs = meta->find("packages");
                        ctx.expect(pkgs != nullptr && pkgs->as_array() != nullptr &&
                                       pkgs->as_array()->size() == 2,
                                   "virtual workspace --no-deps emits only 2 workspace members");
                        if (pkgs != nullptr && pkgs->as_array() != nullptr) {
                            ctx.expect(find_by_string_field(*pkgs->as_array(), "name", "app") !=
                                           nullptr,
                                       "app present in --no-deps");
                            ctx.expect(find_by_string_field(*pkgs->as_array(), "name", "core") !=
                                           nullptr,
                                       "core present in --no-deps");
                            ctx.expect(
                                find_by_string_field(*pkgs->as_array(), "name", "ext-util") ==
                                    nullptr,
                                "ext-util omitted in --no-deps");
                        }
                    }
                }
            }
        }
    }

    return ctx.summary();
}
