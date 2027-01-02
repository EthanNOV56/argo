export module argo.build.script;

import std;
import argo.fs;
import argo.json;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.script`)
// Executes compiled `build.cpp` scripts with isolated `OUT_DIR`/`ARGO_*`
// environment injection, parses Cargo-style `argo:` stdout directives, and
// persists an atomic JSON rerun cache (`.build_script.cache`) for sub-ms hits.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct BuildScriptOutput {
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> link_search = {};
    // Bare library names (`foo`), colon-prefixed filenames (`:libfoo.so`),
    // direct paths (`path/to/libfoo.so`), or static-qualified entries (`static=foo`).
    // `dylib=foo` is normalized to `foo`.
    std::vector<std::string> link_libs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> warnings = {};
    std::vector<std::filesystem::path> rerun_paths = {};
    std::vector<std::string> rerun_envs = {};
    std::vector<std::string> link_args = {};
    std::vector<std::string> pkg_config_paths = {};
};

struct BuildScriptEnv {
    std::filesystem::path manifest_dir;
    std::filesystem::path out_dir;
    std::string pkg_name;
    std::string pkg_version;
    std::string profile = "debug";
    int opt_level = 0;
    bool debug = true;
    std::string target = {};
    std::string toolchain = "clang";
    std::string cxx_compiler = {};
    std::string c_compiler = {};
    std::string cxxflags = {};
    std::string cflags = {};
    std::string stdlib = {};
    std::size_t jobs = 1;
    std::filesystem::path profile_dir = {};
    std::filesystem::path target_dir = {};
};

struct BuildScriptRunResult {
    BuildScriptOutput output = {};
    bool ran = false;
};

// Parses `argo:` stdout directives emitted by a `build.cpp` executable per
// Spec §2.5. Lines not starting with `argo:` are ignored; unknown `argo:`
// directives are recorded in `BuildScriptOutput::warnings`.
[[nodiscard]] BuildScriptOutput
parse_build_script_directives(std::string_view stdout_text,
                              const std::filesystem::path& manifest_dir);

// Executes `script_bin` (or reuses cached output from `cache_path` when the
// script binary, watched paths, and watched environment variables are all
// unchanged). `extra_env` optionally overlays process environment variables
// in isolation (useful for deterministic testing without `setenv`).
[[nodiscard]] std::expected<BuildScriptRunResult, std::string>
execute_build_script(const std::filesystem::path& script_bin,
                     const std::filesystem::path& cache_path, const BuildScriptEnv& env,
                     argo::process::ProcessRunner& runner,
                     const std::map<std::string, std::string>& extra_env = {});

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

struct WatchedPathSnapshot {
    std::filesystem::path path;
    bool exists = false;
    std::int64_t mtime_ns = 0;
    std::uintmax_t size = 0;
};

struct WatchedEnvSnapshot {
    std::string key;
    bool has_value = false;
    std::string value;
};

struct BuildScriptCache {
    std::int64_t script_mtime_ns = 0;
    std::uintmax_t script_size = 0;
    BuildScriptOutput output;
    std::vector<WatchedPathSnapshot> watched_paths;
    std::vector<WatchedEnvSnapshot> watched_envs;
};

[[nodiscard]] std::string_view trim_ws(std::string_view s) noexcept {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

[[nodiscard]] std::filesystem::path strip_trailing_sep(std::filesystem::path p) {
    while (p.filename().empty() && p.has_parent_path() && p.parent_path() != p) {
        p = p.parent_path();
    }
    return p;
}

[[nodiscard]] std::filesystem::path resolve_profile_dir(const BuildScriptEnv& env) {
    if (!env.profile_dir.empty()) {
        return env.profile_dir;
    }
    if (!env.out_dir.empty()) {
        const auto out = strip_trailing_sep(env.out_dir);
        const auto p1 = out.parent_path();
        if (!p1.empty()) {
            // Layout: <profile_dir>/build/out
            if (p1.filename() == "build" && !p1.parent_path().empty()) {
                return p1.parent_path();
            }
            const auto p2 = p1.parent_path();
            // Layout: <profile_dir>/build/<pkg>-<hash>/out
            if (!p2.empty() && p2.filename() == "build" && !p2.parent_path().empty()) {
                return p2.parent_path();
            }
            if (!env.profile.empty() && p1.filename() == env.profile) {
                return p1;
            }
        }
    }
    if (!env.target_dir.empty() && !env.profile.empty()) {
        return env.target.empty() ? (env.target_dir / env.profile)
                                  : (env.target_dir / env.target / env.profile);
    }
    if (!env.manifest_dir.empty() && !env.profile.empty()) {
        const auto base = env.manifest_dir / "target";
        return env.target.empty() ? (base / env.profile) : (base / env.target / env.profile);
    }
    if (!env.out_dir.empty()) {
        return strip_trailing_sep(env.out_dir).parent_path();
    }
    return {};
}

[[nodiscard]] std::filesystem::path
resolve_target_dir(const BuildScriptEnv& env, const std::filesystem::path& profile_dir) {
    if (!env.target_dir.empty()) {
        return env.target_dir;
    }
    if (!profile_dir.empty()) {
        const auto p = strip_trailing_sep(profile_dir);
        auto parent = p.parent_path();
        if (!parent.empty()) {
            // Cross-target layout: <target_dir>/<target_triple>/<profile>
            if (!env.target.empty() && parent.filename() == env.target &&
                !parent.parent_path().empty()) {
                return parent.parent_path();
            }
            return parent;
        }
    }
    if (!env.manifest_dir.empty()) {
        return env.manifest_dir / "target";
    }
    return {};
}

[[nodiscard]] std::string_view detect_host_os() noexcept {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#elif defined(__FreeBSD__)
    return "freebsd";
#else
    return "unknown";
#endif
}

[[nodiscard]] std::string_view detect_host_arch() noexcept {
#if defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#elif defined(__i386__) || defined(_M_IX86)
    return "x86";
#elif defined(__arm__) || defined(_M_ARM)
    return "arm";
#elif defined(__riscv) && (__riscv_xlen == 64)
    return "riscv64";
#else
    return "unknown";
#endif
}

[[nodiscard]] std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

[[nodiscard]] std::string resolve_target_os(std::string_view target_triple) {
    if (target_triple.empty()) {
        return std::string(detect_host_os());
    }
    const std::string lower = to_lower_ascii(target_triple);
    std::vector<std::string_view> parts;
    std::size_t pos = 0;
    while (pos <= lower.size()) {
        const std::size_t dash = lower.find('-', pos);
        if (dash == std::string::npos) {
            parts.push_back(std::string_view(lower).substr(pos));
            break;
        }
        parts.push_back(std::string_view(lower).substr(pos, dash - pos));
        pos = dash + 1;
    }

    // Check android before linux so `aarch64-linux-android` resolves to `android`.
    for (std::size_t i = 1; i < parts.size(); ++i) {
        const std::string_view tok = parts[i];
        if (tok == "android" || tok.starts_with("android")) {
            return "android";
        }
    }
    for (std::size_t i = 1; i < parts.size(); ++i) {
        const std::string_view tok = parts[i];
        if (tok == "windows" || tok.starts_with("windows") || tok == "win32" ||
            tok.starts_with("mingw") || tok == "cygwin") {
            return "windows";
        }
        if (tok == "darwin" || tok.starts_with("darwin") || tok == "macos" ||
            tok.starts_with("macos") || tok.starts_with("macosx")) {
            return "macos";
        }
        if (tok == "linux" || tok.starts_with("linux")) {
            return "linux";
        }
        if (tok == "ios" || tok.starts_with("ios")) {
            return "ios";
        }
        if (tok == "freebsd" || tok.starts_with("freebsd")) {
            return "freebsd";
        }
        if (tok == "netbsd" || tok.starts_with("netbsd")) {
            return "netbsd";
        }
        if (tok == "openbsd" || tok.starts_with("openbsd")) {
            return "openbsd";
        }
        if (tok == "wasi" || tok.starts_with("wasi")) {
            return "wasi";
        }
        if (tok == "emscripten") {
            return "emscripten";
        }
    }
    return "unknown";
}

[[nodiscard]] std::string resolve_target_arch(std::string_view target_triple) {
    if (target_triple.empty()) {
        return std::string(detect_host_arch());
    }
    const std::size_t dash = target_triple.find('-');
    const std::string arch =
        to_lower_ascii(dash == std::string_view::npos ? target_triple : target_triple.substr(0, dash));
    if (arch.empty()) {
        return std::string(detect_host_arch());
    }
    if (arch == "x86_64" || arch == "amd64" || arch == "x64") {
        return "x86_64";
    }
    if (arch == "aarch64" || arch == "arm64") {
        return "aarch64";
    }
    if (arch == "i386" || arch == "i486" || arch == "i586" || arch == "i686" || arch == "x86") {
        return "x86";
    }
    if (arch == "arm" || arch.starts_with("armv") || arch.starts_with("thumb")) {
        return "arm";
    }
    if (arch.starts_with("riscv64")) {
        return "riscv64";
    }
    if (arch.starts_with("riscv32")) {
        return "riscv32";
    }
    return arch;
}

[[nodiscard]] std::map<std::string, std::string>
build_env_map(const BuildScriptEnv& env, const std::map<std::string, std::string>& extra_env) {
    std::map<std::string, std::string> merged = extra_env;
    merged.insert_or_assign("OUT_DIR", env.out_dir.string());
    merged.insert_or_assign("ARGO_MANIFEST_DIR", env.manifest_dir.string());
    merged.insert_or_assign("ARGO_PKG_NAME", env.pkg_name);
    merged.insert_or_assign("ARGO_PKG_VERSION", env.pkg_version);
    merged.insert_or_assign("ARGO_PROFILE", env.profile);
    if (const auto profile_dir = resolve_profile_dir(env); !profile_dir.empty()) {
        merged.insert_or_assign("ARGO_PROFILE_DIR", profile_dir.string());
        if (const auto target_dir = resolve_target_dir(env, profile_dir); !target_dir.empty()) {
            merged.insert_or_assign("ARGO_TARGET_DIR", target_dir.string());
        }
    } else if (!env.target_dir.empty()) {
        merged.insert_or_assign("ARGO_TARGET_DIR", env.target_dir.string());
    }
    merged.insert_or_assign("ARGO_OPT_LEVEL", std::to_string(env.opt_level));
    merged.insert_or_assign("ARGO_DEBUG", env.debug ? "true" : "false");
    merged.insert_or_assign("ARGO_TARGET", env.target);
    merged.insert_or_assign("ARGO_TARGET_OS", resolve_target_os(env.target));
    merged.insert_or_assign("ARGO_TARGET_ARCH", resolve_target_arch(env.target));
    merged.insert_or_assign("ARGO_TOOLCHAIN", env.toolchain);
    if (!env.cxx_compiler.empty()) {
        merged.insert_or_assign("ARGO_CXX", env.cxx_compiler);
    }
    if (!env.c_compiler.empty()) {
        merged.insert_or_assign("ARGO_CC", env.c_compiler);
    }
    if (!env.cxxflags.empty()) {
        merged.insert_or_assign("ARGO_CXXFLAGS", env.cxxflags);
    }
    if (!env.cflags.empty()) {
        merged.insert_or_assign("ARGO_CFLAGS", env.cflags);
    }
    if (!env.stdlib.empty()) {
        merged.insert_or_assign("ARGO_STDLIB", env.stdlib);
    }
    if (env.jobs > 0) {
        merged.insert_or_assign("ARGO_JOBS", std::to_string(env.jobs));
    }
    return merged;
}

[[nodiscard]] WatchedPathSnapshot snapshot_path(const std::filesystem::path& path) noexcept {
    WatchedPathSnapshot snap;
    snap.path = path;

    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec || !exists) {
        snap.exists = false;
        return snap;
    }
    snap.exists = true;

    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (!ec) {
        snap.mtime_ns = static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(mtime.time_since_epoch()).count());
    }

    std::error_code reg_ec;
    if (std::filesystem::is_regular_file(path, reg_ec) && !reg_ec) {
        std::error_code sz_ec;
        const auto sz = std::filesystem::file_size(path, sz_ec);
        if (!sz_ec) {
            snap.size = sz;
        }
    }
    return snap;
}

[[nodiscard]] bool env_key_equal(std::string_view a, std::string_view b) noexcept {
#ifdef _WIN32
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
#else
    return a == b;
#endif
}

[[nodiscard]] WatchedEnvSnapshot
snapshot_env(const std::string& key, const std::map<std::string, std::string>& injected_env) {
    WatchedEnvSnapshot snap;
    snap.key = key;
    if (const auto it = injected_env.find(key); it != injected_env.end()) {
        snap.has_value = true;
        snap.value = it->second;
        return snap;
    }
#ifdef _WIN32
    for (const auto& [k, v] : injected_env) {
        if (env_key_equal(k, key)) {
            snap.has_value = true;
            snap.value = v;
            return snap;
        }
    }
#endif
    if (const char* val = std::getenv(key.c_str()); val != nullptr) {
        snap.has_value = true;
        snap.value = val;
    }
    return snap;
}

[[nodiscard]] std::vector<std::filesystem::path>
collect_default_watch_paths(const std::filesystem::path& manifest_dir) {
    std::vector<std::filesystem::path> paths;
    paths.push_back(manifest_dir / "Argo.toml");
    paths.push_back(manifest_dir / "build.cpp");

    for (const std::string_view sub : {"src", "include"}) {
        const auto dir = manifest_dir / sub;
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec) || ec) {
            continue;
        }
        paths.push_back(dir);
        std::error_code it_ec;
        for (std::filesystem::recursive_directory_iterator it(dir, it_ec), end; it != end && !it_ec;
             it.increment(it_ec)) {
            std::error_code entry_ec;
            if (it->is_regular_file(entry_ec) && !entry_ec) {
                paths.push_back(it->path());
            }
        }
    }

    std::ranges::sort(paths);
    const auto dup = std::ranges::unique(paths);
    paths.erase(dup.begin(), dup.end());
    return paths;
}

[[nodiscard]] argo::json::JsonValue to_json_array(const std::vector<std::string>& items) {
    argo::json::JsonValue::Array arr;
    arr.reserve(items.size());
    for (const auto& s : items) {
        arr.emplace_back(s);
    }
    return argo::json::JsonValue{std::move(arr)};
}

[[nodiscard]] argo::json::JsonValue
to_json_path_array(const std::vector<std::filesystem::path>& ps) {
    argo::json::JsonValue::Array arr;
    arr.reserve(ps.size());
    for (const auto& p : ps) {
        arr.emplace_back(p.string());
    }
    return argo::json::JsonValue{std::move(arr)};
}

[[nodiscard]] bool read_string_array(const argo::json::JsonValue& obj, std::string_view key,
                                     std::vector<std::string>& out) {
    const auto* val = obj.find(key);
    if (val == nullptr) {
        return false;
    }
    const auto* arr = val->as_array();
    if (arr == nullptr) {
        return false;
    }
    out.clear();
    out.reserve(arr->size());
    for (const auto& elem : *arr) {
        const auto* s = elem.as_string();
        if (s == nullptr) {
            return false;
        }
        out.push_back(*s);
    }
    return true;
}

[[nodiscard]] bool read_path_array(const argo::json::JsonValue& obj, std::string_view key,
                                   std::vector<std::filesystem::path>& out) {
    std::vector<std::string> raw;
    if (!read_string_array(obj, key, raw)) {
        return false;
    }
    out.clear();
    out.reserve(raw.size());
    for (auto& s : raw) {
        out.emplace_back(std::move(s));
    }
    return true;
}

[[nodiscard]] std::string serialize_cache(const BuildScriptCache& cache) {
    argo::json::JsonValue::Object out_obj;
    out_obj.emplace("include_dirs", to_json_array(cache.output.include_dirs));
    out_obj.emplace("link_search", to_json_array(cache.output.link_search));
    out_obj.emplace("link_libs", to_json_array(cache.output.link_libs));
    out_obj.emplace("link_args", to_json_array(cache.output.link_args));
    out_obj.emplace("pkg_config_paths", to_json_array(cache.output.pkg_config_paths));
    out_obj.emplace("defines", to_json_array(cache.output.defines));
    out_obj.emplace("flags", to_json_array(cache.output.flags));
    out_obj.emplace("warnings", to_json_array(cache.output.warnings));
    out_obj.emplace("rerun_paths", to_json_path_array(cache.output.rerun_paths));
    out_obj.emplace("rerun_envs", to_json_array(cache.output.rerun_envs));

    argo::json::JsonValue::Array wp_arr;
    wp_arr.reserve(cache.watched_paths.size());
    for (const auto& wp : cache.watched_paths) {
        argo::json::JsonValue::Object entry;
        entry.emplace("path", wp.path.string());
        entry.emplace("exists", wp.exists);
        entry.emplace("mtime_ns", wp.mtime_ns);
        entry.emplace("size", static_cast<std::int64_t>(wp.size));
        wp_arr.emplace_back(std::move(entry));
    }

    argo::json::JsonValue::Array we_arr;
    we_arr.reserve(cache.watched_envs.size());
    for (const auto& we : cache.watched_envs) {
        argo::json::JsonValue::Object entry;
        entry.emplace("key", we.key);
        entry.emplace("has_value", we.has_value);
        entry.emplace("value", we.value);
        we_arr.emplace_back(std::move(entry));
    }

    argo::json::JsonValue::Object root;
    root.emplace("version", std::int64_t{2});
    root.emplace("script_mtime_ns", cache.script_mtime_ns);
    root.emplace("script_size", static_cast<std::int64_t>(cache.script_size));
    root.emplace("output", argo::json::JsonValue{std::move(out_obj)});
    root.emplace("watched_paths", argo::json::JsonValue{std::move(wp_arr)});
    root.emplace("watched_envs", argo::json::JsonValue{std::move(we_arr)});

    return argo::json::serialize_json(argo::json::JsonValue{std::move(root)}, /*pretty=*/true);
}

[[nodiscard]] std::optional<BuildScriptCache> load_cache(const std::filesystem::path& cache_path) {
    const auto text = argo::fs::read_text_file(cache_path);
    if (!text) {
        return std::nullopt;
    }
    const auto parsed = argo::json::parse_json(*text);
    if (!parsed || !parsed->is_object()) {
        return std::nullopt;
    }

    const auto* ver = parsed->find("version");
    if (ver == nullptr || ver->as_int() == nullptr || *ver->as_int() != 2) {
        return std::nullopt;
    }

    const auto* smtime = parsed->find("script_mtime_ns");
    const auto* ssize = parsed->find("script_size");
    const auto* out_val = parsed->find("output");
    const auto* wp_val = parsed->find("watched_paths");
    const auto* we_val = parsed->find("watched_envs");
    if (smtime == nullptr || smtime->as_int() == nullptr || ssize == nullptr ||
        ssize->as_int() == nullptr || *ssize->as_int() < 0 || out_val == nullptr ||
        !out_val->is_object() || wp_val == nullptr || wp_val->as_array() == nullptr ||
        we_val == nullptr || we_val->as_array() == nullptr) {
        return std::nullopt;
    }

    BuildScriptCache cache;
    cache.script_mtime_ns = *smtime->as_int();
    cache.script_size = static_cast<std::uintmax_t>(*ssize->as_int());

    if (!read_string_array(*out_val, "include_dirs", cache.output.include_dirs) ||
        !read_string_array(*out_val, "link_search", cache.output.link_search) ||
        !read_string_array(*out_val, "link_libs", cache.output.link_libs) ||
        !read_string_array(*out_val, "link_args", cache.output.link_args) ||
        !read_string_array(*out_val, "defines", cache.output.defines) ||
        !read_string_array(*out_val, "flags", cache.output.flags) ||
        !read_string_array(*out_val, "warnings", cache.output.warnings) ||
        !read_path_array(*out_val, "rerun_paths", cache.output.rerun_paths) ||
        !read_string_array(*out_val, "rerun_envs", cache.output.rerun_envs)) {
        return std::nullopt;
    }

    if (out_val->find("pkg_config_paths") != nullptr) {
        if (!read_string_array(*out_val, "pkg_config_paths", cache.output.pkg_config_paths)) {
            return std::nullopt;
        }
    }

    for (const auto& entry : *wp_val->as_array()) {
        if (!entry.is_object()) {
            return std::nullopt;
        }
        const auto* p = entry.find("path");
        const auto* ex = entry.find("exists");
        const auto* mt = entry.find("mtime_ns");
        const auto* sz = entry.find("size");
        if (p == nullptr || p->as_string() == nullptr || ex == nullptr ||
            ex->as_bool() == nullptr || mt == nullptr || mt->as_int() == nullptr || sz == nullptr ||
            sz->as_int() == nullptr || *sz->as_int() < 0) {
            return std::nullopt;
        }
        cache.watched_paths.push_back(WatchedPathSnapshot{
            std::filesystem::path(*p->as_string()),
            *ex->as_bool(),
            *mt->as_int(),
            static_cast<std::uintmax_t>(*sz->as_int()),
        });
    }

    for (const auto& entry : *we_val->as_array()) {
        if (!entry.is_object()) {
            return std::nullopt;
        }
        const auto* k = entry.find("key");
        const auto* hv = entry.find("has_value");
        const auto* v = entry.find("value");
        if (k == nullptr || k->as_string() == nullptr || hv == nullptr ||
            hv->as_bool() == nullptr || v == nullptr || v->as_string() == nullptr) {
            return std::nullopt;
        }
        cache.watched_envs.push_back(
            WatchedEnvSnapshot{*k->as_string(), *hv->as_bool(), *v->as_string()});
    }

    return cache;
}

[[nodiscard]] bool is_cache_fresh(const BuildScriptCache& cache,
                                  const argo::fs::FileMeta& script_meta,
                                  const std::map<std::string, std::string>& injected_env) {
    if (cache.script_mtime_ns != script_meta.mtime_ns || cache.script_size != script_meta.size) {
        return false;
    }
    for (const auto& wp : cache.watched_paths) {
        const WatchedPathSnapshot now = snapshot_path(wp.path);
        if (now.exists != wp.exists || now.mtime_ns != wp.mtime_ns || now.size != wp.size) {
            return false;
        }
    }
    for (const auto& we : cache.watched_envs) {
        const WatchedEnvSnapshot now = snapshot_env(we.key, injected_env);
        if (now.has_value != we.has_value || now.value != we.value) {
            return false;
        }
    }
    return true;
}

} // namespace

BuildScriptOutput parse_build_script_directives(std::string_view stdout_text,
                                                const std::filesystem::path& manifest_dir) {
    BuildScriptOutput out;
    std::string_view remaining = stdout_text;

    while (!remaining.empty()) {
        const std::size_t nl = remaining.find('\n');
        std::string_view line =
            (nl == std::string_view::npos) ? remaining : remaining.substr(0, nl);
        if (nl == std::string_view::npos) {
            remaining = {};
        } else {
            remaining.remove_prefix(nl + 1);
        }
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        constexpr std::string_view kPrefix = "argo:";
        if (!line.starts_with(kPrefix)) {
            continue;
        }
        const std::string_view body = line.substr(kPrefix.size());
        const std::size_t eq = body.find('=');
        if (eq == std::string_view::npos) {
            out.warnings.push_back(std::format("unknown build.cpp directive '{}'", line));
            continue;
        }

        const std::string_view key = body.substr(0, eq);
        const std::string_view val = body.substr(eq + 1);

        if (key == "rerun-if-changed") {
            if (!val.empty()) {
                std::filesystem::path p(val);
                if (p.is_relative() && !manifest_dir.empty()) {
                    p = manifest_dir / p;
                }
                out.rerun_paths.push_back(std::move(p));
            }
        } else if (key == "rerun-if-env-changed") {
            if (!val.empty()) {
                out.rerun_envs.emplace_back(val);
            }
        } else if (key == "include-dir") {
            if (!val.empty()) {
                out.include_dirs.emplace_back(val);
            }
        } else if (key == "link-search") {
            std::string_view dir = val;
            constexpr std::string_view kNative = "native=";
            if (dir.starts_with(kNative)) {
                dir.remove_prefix(kNative.size());
            }
            if (!dir.empty()) {
                out.link_search.emplace_back(dir);
            }
        } else if (key == "link-lib") {
            std::string_view lib = val;
            constexpr std::string_view kDylib = "dylib=";
            if (lib.starts_with(kDylib)) {
                lib.remove_prefix(kDylib.size());
            }
            if (!lib.empty()) {
                out.link_libs.emplace_back(lib);
            }
        } else if (key == "link-arg" || key == "link-flag") {
            if (!val.empty()) {
                out.link_args.emplace_back(val);
            }
        } else if (key == "pkg-config-path") {
            if (!val.empty()) {
                out.pkg_config_paths.emplace_back(val);
            }
        } else if (key == "define") {
            if (!val.empty()) {
                out.defines.emplace_back(val);
            }
        } else if (key == "flag") {
            if (!val.empty()) {
                out.flags.emplace_back(val);
            }
        } else if (key == "warning") {
            out.warnings.emplace_back(val);
        } else {
            out.warnings.push_back(std::format("unknown build.cpp directive 'argo:{}'", key));
        }
    }

    return out;
}

std::expected<BuildScriptRunResult, std::string>
execute_build_script(const std::filesystem::path& script_bin,
                     const std::filesystem::path& cache_path, const BuildScriptEnv& env,
                     argo::process::ProcessRunner& runner,
                     const std::map<std::string, std::string>& extra_env) {
    const auto injected_env = build_env_map(env, extra_env);
    const argo::fs::FileMeta script_meta =
        argo::fs::file_meta(script_bin).value_or(argo::fs::FileMeta{0, 0});

    if (!cache_path.empty()) {
        if (const auto cached = load_cache(cache_path);
            cached && is_cache_fresh(*cached, script_meta, injected_env)) {
            return BuildScriptRunResult{cached->output, /*ran=*/false};
        }
    }

    if (!env.out_dir.empty()) {
        if (auto mk = argo::fs::create_directories(env.out_dir); !mk) {
            return std::unexpected(std::format("failed to create build script OUT_DIR '{}': {}",
                                               env.out_dir.string(), mk.error()));
        }
    }

    argo::process::CommandSpec spec;
    spec.args = {script_bin.string()};
    if (!env.manifest_dir.empty()) {
        spec.working_dir = env.manifest_dir;
    }
    spec.env_overrides = injected_env;
    spec.capture_stderr_separately = true;

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(std::format("failed to execute build script '{}': {}",
                                           script_bin.string(), res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view err =
            !res->stderr_output.empty() ? trim_ws(res->stderr_output) : trim_ws(res->output);
        return std::unexpected(std::format("build script '{}' failed with exit code {}: {}",
                                           script_bin.string(), res->exit_code, err));
    }

    const std::string_view stdout_view =
        (res->stdout_output.empty() && res->stderr_output.empty() && !res->output.empty())
            ? std::string_view(res->output)
            : std::string_view(res->stdout_output);
    BuildScriptOutput parsed = parse_build_script_directives(stdout_view, env.manifest_dir);

    if (!cache_path.empty()) {
        BuildScriptCache cache;
        cache.script_mtime_ns = script_meta.mtime_ns;
        cache.script_size = script_meta.size;
        cache.output = parsed;

        const bool has_explicit_rerun = !parsed.rerun_paths.empty() || !parsed.rerun_envs.empty();
        const std::vector<std::filesystem::path> watch_paths =
            has_explicit_rerun ? parsed.rerun_paths : collect_default_watch_paths(env.manifest_dir);

        cache.watched_paths.reserve(watch_paths.size());
        for (const auto& p : watch_paths) {
            cache.watched_paths.push_back(snapshot_path(p));
        }

        cache.watched_envs.reserve(parsed.rerun_envs.size());
        for (const auto& key : parsed.rerun_envs) {
            cache.watched_envs.push_back(snapshot_env(key, injected_env));
        }

        if (const auto parent = cache_path.parent_path(); !parent.empty()) {
            if (auto mk = argo::fs::create_directories(parent); !mk) {
                return std::unexpected(mk.error());
            }
        }
        if (auto w = argo::fs::write_text_file_atomic(cache_path, serialize_cache(cache)); !w) {
            return std::unexpected(w.error());
        }
    }

    return BuildScriptRunResult{std::move(parsed), /*ran=*/true};
}

} // namespace argo::build
