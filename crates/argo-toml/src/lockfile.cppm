export module argo.lockfile;

import std;
import argo.fs;
import argo.toml;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.lockfile`)
// Deterministic `Argo.lock` parser and serializer (Spec §2.3).
// ---------------------------------------------------------------------------

export namespace argo::lockfile {

struct LockedPackage {
    std::string name;
    std::string version;
    std::string source = {};
    std::string checksum = {};
    std::vector<std::string> dependencies = {};

    [[nodiscard]] bool operator==(const LockedPackage&) const = default;
};

struct Lockfile {
    std::int64_t version = 1;
    std::vector<LockedPackage> packages = {};

    [[nodiscard]] bool operator==(const Lockfile&) const = default;
};

// Parses raw `Argo.lock` TOML text into a validated `Lockfile`.
[[nodiscard]] std::expected<Lockfile, std::string> parse_lockfile(std::string_view toml_text);

// Reads and parses `Argo.lock` from `lockfile_path`.
[[nodiscard]] std::expected<Lockfile, std::string>
load_lockfile(const std::filesystem::path& lockfile_path);

// Deterministically serializes `lockfile` to `Argo.lock` TOML text:
// `[[package]]` entries are sorted lexicographically by `(name, version, source)`
// and each entry's `dependencies` array is sorted lexicographically.
[[nodiscard]] std::string serialize_lockfile(const Lockfile& lockfile);

// Atomically writes `serialize_lockfile(lockfile)` to `lockfile_path`.
[[nodiscard]] std::expected<void, std::string>
save_lockfile_atomic(const std::filesystem::path& lockfile_path, const Lockfile& lockfile);

} // namespace argo::lockfile

// ---------------------------------------------------------------------------
// Module-private helpers & public API implementations
// ---------------------------------------------------------------------------

namespace argo::lockfile {

namespace {

[[nodiscard]] std::string escape_toml_string(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (const char c : s) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    out.push_back('"');
    return out;
}

} // namespace

std::expected<Lockfile, std::string> parse_lockfile(std::string_view toml_text) {
    const auto doc = argo::toml::parse(toml_text);
    if (!doc) {
        return std::unexpected(std::format("invalid Argo.lock: {}", doc.error()));
    }

    const auto version = doc->get_int("", "version");
    if (!version) {
        return std::unexpected("Argo.lock is missing required integer 'version'");
    }
    if (*version != 1) {
        return std::unexpected(
            std::format("unsupported Argo.lock version {} (expected 1)", *version));
    }

    Lockfile lockfile;
    lockfile.version = *version;

    if (const auto* pkgs = doc->get_table_array("package")) {
        lockfile.packages.reserve(pkgs->size());
        for (std::size_t i = 0; i < pkgs->size(); ++i) {
            const auto& tbl = (*pkgs)[i];
            const auto name_it = tbl.find("name");
            const auto name = (name_it != tbl.end()) ? name_it->second.as_string() : std::nullopt;
            if (!name || name->empty()) {
                return std::unexpected(
                    std::format("Argo.lock [[package]][{}] is missing required 'name'", i));
            }

            const auto ver_it = tbl.find("version");
            const auto ver = (ver_it != tbl.end()) ? ver_it->second.as_string() : std::nullopt;
            if (!ver || ver->empty()) {
                return std::unexpected(
                    std::format("Argo.lock package '{}' is missing required 'version'", *name));
            }

            LockedPackage pkg;
            pkg.name = std::string(*name);
            pkg.version = std::string(*ver);

            if (const auto src_it = tbl.find("source"); src_it != tbl.end()) {
                const auto src = src_it->second.as_string();
                if (!src) {
                    return std::unexpected(
                        std::format("Argo.lock package '{}' has non-string 'source'", *name));
                }
                pkg.source = std::string(*src);
            }

            if (const auto cksum_it = tbl.find("checksum"); cksum_it != tbl.end()) {
                const auto cksum = cksum_it->second.as_string();
                if (!cksum) {
                    return std::unexpected(
                        std::format("Argo.lock package '{}' has non-string 'checksum'", *name));
                }
                pkg.checksum = std::string(*cksum);
            }

            if (const auto deps_it = tbl.find("dependencies"); deps_it != tbl.end()) {
                const auto* deps = deps_it->second.as_string_array();
                if (deps == nullptr) {
                    return std::unexpected(std::format(
                        "Argo.lock package '{}' has non-string-array 'dependencies'", *name));
                }
                pkg.dependencies = *deps;
            }

            lockfile.packages.push_back(std::move(pkg));
        }
    }

    return lockfile;
}

std::expected<Lockfile, std::string> load_lockfile(const std::filesystem::path& lockfile_path) {
    return argo::fs::read_text_file(lockfile_path).and_then(parse_lockfile);
}

std::string serialize_lockfile(const Lockfile& lockfile) {
    std::vector<LockedPackage> sorted = lockfile.packages;
    std::ranges::sort(sorted, [](const LockedPackage& a, const LockedPackage& b) {
        return std::tie(a.name, a.version, a.source) < std::tie(b.name, b.version, b.source);
    });

    std::string out;
    out += "# This file is automatically @generated by Argo.\n";
    out += "# It is not intended for manual editing.\n";
    out += std::format("version = {}\n", lockfile.version);

    for (auto& pkg : sorted) {
        out += "\n[[package]]\n";
        out += std::format("name = {}\n", escape_toml_string(pkg.name));
        out += std::format("version = {}\n", escape_toml_string(pkg.version));
        if (!pkg.source.empty()) {
            out += std::format("source = {}\n", escape_toml_string(pkg.source));
        }
        if (!pkg.checksum.empty()) {
            out += std::format("checksum = {}\n", escape_toml_string(pkg.checksum));
        }
        if (!pkg.dependencies.empty()) {
            std::ranges::sort(pkg.dependencies);
            out += "dependencies = [\n";
            for (const auto& dep : pkg.dependencies) {
                out += std::format("    {},\n", escape_toml_string(dep));
            }
            out += "]\n";
        }
    }

    return out;
}

std::expected<void, std::string> save_lockfile_atomic(const std::filesystem::path& lockfile_path,
                                                      const Lockfile& lockfile) {
    if (const auto parent = lockfile_path.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }
    return argo::fs::write_text_file_atomic(lockfile_path, serialize_lockfile(lockfile));
}

} // namespace argo::lockfile
