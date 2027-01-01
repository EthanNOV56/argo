import std;
import argo.build.doc;
import argo.fs;
import argo.json;
import argo.test;

namespace {

using argo::build::doc::DocItem;
using argo::build::doc::DocItemKind;
using argo::build::doc::extract_module_docs;
using argo::build::doc::extract_module_docs_from_file;
using argo::build::doc::generate_docs;
using argo::build::doc::html_escape;
using argo::build::doc::ModuleDoc;
using argo::build::doc::PackageDocInput;
using argo::build::doc::render_markdown_safe;
using argo::build::doc::sanitize_module_filename;

[[nodiscard]] const DocItem* find_item(const ModuleDoc& doc, std::string_view name,
                                       DocItemKind kind) {
    for (const auto& item : doc.items) {
        if (item.name == name && item.kind == kind) {
            return &item;
        }
    }
    return nullptr;
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. HTML escaping & XSS defense
    {
        const std::string escaped = html_escape(R"(<script>alert("xss" & '1')</script>)");
        ctx.expect_eq(
            escaped,
            std::string("&lt;script&gt;alert(&quot;xss&quot; &amp; &#39;1&#39;)&lt;/script&gt;"),
            "html_escape escapes all 5 HTML metacharacters");

        const std::string md = render_markdown_safe(
            "# Heading <img src=x onerror=alert(1)>\n\n"
            "Click [safe](https://example.com) and [evil](javascript:alert(1)) and "
            "[data](data:text/html,hi).\n\n"
            "- item `a < b`\n\n"
            "```cpp\nint x = a < b && c > d;\n```\n");
        ctx.expect(md.find("<script>") == std::string::npos, "no raw script tag");
        ctx.expect(md.find("<img") == std::string::npos, "raw img tag escaped");
        ctx.expect(md.find("javascript:") == std::string::npos, "javascript: URL blocked");
        ctx.expect(md.find("data:text/html") == std::string::npos, "data: URL blocked");
        ctx.expect(md.find("<a href=\"https://example.com\">safe</a>") != std::string::npos,
                   "https link preserved");
        ctx.expect(md.find("<code>a &lt; b</code>") != std::string::npos, "inline code escaped");
        ctx.expect(md.find("int x = a &lt; b &amp;&amp; c &gt; d;") != std::string::npos,
                   "code block escaped");
    }

    // 2. Module filename sanitization
    {
        ctx.expect_eq(sanitize_module_filename("argo.semver"), std::string("argo.semver.html"),
                      "normal module filename");
        ctx.expect_eq(sanitize_module_filename("argo.core:detail"),
                      std::string("argo.core--detail.html"), "partition colon sanitized");
        const std::string trav = sanitize_module_filename("../../etc/passwd");
        ctx.expect(trav.find("..") == std::string::npos && trav.find('/') == std::string::npos,
                   "path traversal neutralized");
    }

    // 3. Comprehensive C++23 extraction (docs, namespaces, structs, classes, enums, aliases,
    //    concepts, templates, functions, constants, reexports, body skipping, private cutoff)
    {
        constexpr std::string_view kSource = R"CPP(
// Top-level license header separated by blank line (must NOT attach to items!)

//! Module-level overview for demo.math.
//! Provides vector math primitives.

export module demo.math;

import std;
export import demo.core;

export namespace demo::math {

/// A 2D point struct.
/// Supports basic geometry.
struct Point {
    double x = 0.0;
    double y = 0.0;
    double helper_inside_struct() { return x + y; }
};

/**
 * Stateful matrix builder class.
 */
class Matrix final : public Point {
  public:
    void internal_method() {}
};

// Rounding mode for scalar operations.
// Contiguous line comments attach cleanly.
enum class Rounding : std::uint8_t {
    Floor,
    Ceil,
};

/// Alias for scalar precision.
using Scalar = double;

/// Numeric concept constraint.
template <typename T>
concept Arithmetic = std::is_arithmetic_v<T>;

/// Adds two values and returns their sum.
template <Arithmetic T>
[[nodiscard]] constexpr T add(T a, T b) noexcept {
    int secret_local = 0;
    return a + b + static_cast<T>(secret_local);
}

// Constant pi approximation.
inline constexpr double kPi = 3.14159;

} // namespace demo::math

// Non-exported implementation namespace must be ignored!
namespace demo::math {
void private_impl_helper() {}
struct PrivateDetail {};
} // namespace demo::math

module :private;
export void after_private_fragment() {}
)CPP";

        const ModuleDoc doc = extract_module_docs(kSource, "src/math.cppm");
        ctx.expect_eq(doc.module_name, std::string("demo.math"), "module_name extracted");
        ctx.expect_eq(doc.rel_path, std::string("src/math.cppm"), "rel_path preserved");
        ctx.expect(doc.overview.find("Module-level overview for demo.math.") != std::string::npos,
                   "//! module overview extracted");
        ctx.expect(doc.overview.find("license header") == std::string::npos,
                   "blank-line separated license header excluded from overview");
        ctx.expect_eq(doc.reexports.size(), std::size_t{1}, "1 re-export extracted");
        ctx.expect(!doc.reexports.empty() && doc.reexports[0] == "demo.core",
                   "reexport is demo.core");

        const auto* ns = find_item(doc, "demo::math", DocItemKind::Namespace);
        ctx.expect(ns != nullptr, "export namespace demo::math extracted");

        const auto* pt = find_item(doc, "Point", DocItemKind::Struct);
        ctx.expect(pt != nullptr, "struct Point extracted");
        if (pt) {
            ctx.expect_eq(pt->qualified, std::string("demo::math::Point"), "qualified Point");
            ctx.expect(pt->doc_comment.find("A 2D point struct.") != std::string::npos,
                       "/// doc comment attached to Point");
            ctx.expect(pt->signature.find("helper_inside_struct") == std::string::npos,
                       "struct body not leaked into signature");
        }
        ctx.expect(find_item(doc, "helper_inside_struct", DocItemKind::Function) == nullptr,
                   "struct member function not extracted as top-level fn");

        const auto* mat = find_item(doc, "Matrix", DocItemKind::Class);
        ctx.expect(mat != nullptr, "class Matrix extracted");
        if (mat) {
            ctx.expect(mat->doc_comment.find("Stateful matrix builder class.") != std::string::npos,
                       "/** */ block doc attached to Matrix");
            ctx.expect(mat->signature.find("class Matrix final : public Point") !=
                           std::string::npos,
                       "class signature preserves final and base");
        }

        const auto* rnd = find_item(doc, "Rounding", DocItemKind::Enum);
        ctx.expect(rnd != nullptr, "enum class Rounding extracted");
        if (rnd) {
            ctx.expect(rnd->doc_comment.find("Contiguous line comments") != std::string::npos,
                       "contiguous // doc attached to enum");
            ctx.expect(rnd->signature.find("enum class Rounding") != std::string::npos,
                       "enum signature clean");
        }

        const auto* alias = find_item(doc, "Scalar", DocItemKind::TypeAlias);
        ctx.expect(alias != nullptr, "using Scalar alias extracted");
        if (alias) {
            ctx.expect(alias->signature.find("using Scalar = double;") != std::string::npos,
                       "using signature exact");
        }

        const auto* conc = find_item(doc, "Arithmetic", DocItemKind::Concept);
        ctx.expect(conc != nullptr, "concept Arithmetic extracted");

        const auto* fn = find_item(doc, "add", DocItemKind::Function);
        ctx.expect(fn != nullptr, "template function add extracted");
        if (fn) {
            ctx.expect_eq(fn->qualified, std::string("demo::math::add"), "qualified add");
            ctx.expect(fn->signature.find("template <Arithmetic T>") != std::string::npos,
                       "function signature preserves template header");
            ctx.expect(fn->signature.find("secret_local") == std::string::npos,
                       "function body omitted from signature");
        }

        const auto* kpi = find_item(doc, "kPi", DocItemKind::Constant);
        ctx.expect(kpi != nullptr, "constexpr constant kPi extracted");

        ctx.expect(find_item(doc, "private_impl_helper", DocItemKind::Function) == nullptr,
                   "non-exported namespace function excluded");
        ctx.expect(find_item(doc, "PrivateDetail", DocItemKind::Struct) == nullptr,
                   "non-exported namespace struct excluded");
        ctx.expect(find_item(doc, "after_private_fragment", DocItemKind::Function) == nullptr,
                   "items after module :private; excluded");
    }

    // 4. Multi-module HTML + search-index.json generation + XSS escaping in output
    {
        auto tmp = argo::test::TempDir::create("doc-gen");
        ctx.expect(tmp.has_value(), "create temp dir for generate_docs");
        if (tmp) {
            const ModuleDoc core_mod =
                extract_module_docs("//! Core utilities with <script>alert(1)</script> safety.\n"
                                    "export module demo.core;\n"
                                    "export namespace demo::core {\n"
                                    "/// Returns `x < y` safely.\n"
                                    "int compare(int x, int y);\n"
                                    "}\n",
                                    "src/core.cppm");
            const ModuleDoc app_mod = extract_module_docs("//! App module.\n"
                                                          "export module demo.app;\n"
                                                          "export import demo.core;\n"
                                                          "export int run_app();\n",
                                                          "src/app.cppm");

            std::vector<PackageDocInput> pkgs;
            pkgs.push_back(PackageDocInput{
                .package_name = "demo",
                .version = "0.4.0",
                .description = "Demo package",
                .modules = {core_mod, app_mod},
            });

            const auto out_dir = tmp->path() / "doc";
            auto gen = generate_docs(pkgs, out_dir);
            ctx.expect(gen.has_value(), "generate_docs succeeds");
            if (gen) {
                ctx.expect_eq(gen->module_count, std::size_t{2}, "2 module pages generated");
                ctx.expect(gen->item_count >= 3, "extracted items indexed");

                auto idx_html = argo::fs::read_text_file(out_dir / "index.html");
                ctx.expect(idx_html.has_value(), "index.html exists and is readable");
                if (idx_html) {
                    ctx.expect(idx_html->find("demo.core.html") != std::string::npos,
                               "index links to demo.core.html");
                    ctx.expect(idx_html->find("prefers-color-scheme: dark") != std::string::npos,
                               "embedded dark/light CSS present");
                    ctx.expect(idx_html->find("<script>alert(1)</script>") == std::string::npos,
                               "XSS script payload escaped in index.html");
                    ctx.expect(idx_html->find("https://") == std::string::npos &&
                                   idx_html->find("http://") == std::string::npos,
                               "zero external URLs in generated index.html");
                }

                auto app_html = argo::fs::read_text_file(out_dir / "demo.app.html");
                ctx.expect(app_html.has_value(), "demo.app.html exists");
                if (app_html) {
                    ctx.expect(app_html->find("href=\"demo.core.html\"") != std::string::npos,
                               "cross-link from demo.app to demo.core present");
                    ctx.expect(app_html->find("aside class=\"sidebar\"") != std::string::npos,
                               "sidebar nav present");
                }

                auto core_html = argo::fs::read_text_file(out_dir / "demo.core.html");
                ctx.expect(core_html.has_value(), "demo.core.html exists");
                if (core_html) {
                    ctx.expect(core_html->find("<script>alert(1)</script>") == std::string::npos,
                               "XSS script payload escaped in demo.core.html");
                    ctx.expect(core_html->find("&lt;script&gt;alert(1)&lt;/script&gt;") !=
                                   std::string::npos,
                               "escaped script text preserved cleanly");
                }

                auto json_txt = argo::fs::read_text_file(out_dir / "search-index.json");
                ctx.expect(json_txt.has_value(), "search-index.json exists");
                if (json_txt) {
                    auto parsed = argo::json::parse_json(*json_txt);
                    ctx.expect(parsed.has_value() && parsed->is_array(),
                               "search-index.json parses as valid JSON array");
                    if (parsed && parsed->as_array()) {
                        ctx.expect(parsed->as_array()->size() >= 5,
                                   "search-index.json contains module and item records");
                    }
                }
            }
        }
    }

    // 5. Live extraction on real repository module: crates/argo-semver/src/semver.cppm
    {
        const std::filesystem::path semver_path = "crates/argo-semver/src/semver.cppm";
        if (auto ex = argo::fs::exists(semver_path); ex && *ex) {
            auto live_doc = extract_module_docs_from_file(semver_path, ".");
            ctx.expect(live_doc.has_value(), "live extraction on semver.cppm succeeds");
            if (live_doc) {
                ctx.expect_eq(live_doc->module_name, std::string("argo.semver"),
                              "semver module_name is argo.semver");
                ctx.expect(std::ranges::find(live_doc->imports, "std") != live_doc->imports.end(),
                           "semver imports std");
                ctx.expect(find_item(*live_doc, "PreId", DocItemKind::Struct) != nullptr,
                           "extracts struct PreId");
                ctx.expect(find_item(*live_doc, "Version", DocItemKind::Struct) != nullptr,
                           "extracts struct Version");
                ctx.expect(find_item(*live_doc, "parse_version", DocItemKind::Function) != nullptr,
                           "extracts fn parse_version");
                ctx.expect(find_item(*live_doc, "BoundKind", DocItemKind::Enum) != nullptr,
                           "extracts enum BoundKind");
                const auto* vs = find_item(*live_doc, "VersionSet", DocItemKind::Struct);
                ctx.expect(vs != nullptr, "extracts struct VersionSet");
                if (vs) {
                    ctx.expect(vs->doc_comment.find("Canonical normalized union") !=
                                   std::string::npos,
                               "extracts preceding // doc comment on VersionSet");
                }
                ctx.expect(find_item(*live_doc, "ComparatorOp", DocItemKind::Enum) != nullptr,
                           "extracts enum ComparatorOp");
                ctx.expect(find_item(*live_doc, "VersionReq", DocItemKind::Struct) != nullptr,
                           "extracts struct VersionReq");
                ctx.expect(find_item(*live_doc, "parse_version_req", DocItemKind::Function) !=
                               nullptr,
                           "extracts fn parse_version_req");
                // Private implementation helpers in non-exported namespace must NOT appear.
                ctx.expect(find_item(*live_doc, "is_ascii_digit", DocItemKind::Function) == nullptr,
                           "private impl helper is_ascii_digit excluded");
                ctx.expect(find_item(*live_doc, "parse_u64_strict", DocItemKind::Function) ==
                               nullptr,
                           "private impl helper parse_u64_strict excluded");
            }
        }
    }

    return ctx.summary();
}
