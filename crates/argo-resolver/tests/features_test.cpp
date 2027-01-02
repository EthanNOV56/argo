import std;
import argo.test;
import argo.manifest;
import argo.features;

namespace {

[[nodiscard]] argo::manifest::Manifest must_parse(std::string_view toml) {
    auto res = argo::manifest::parse_manifest(toml);
    if (!res) {
        std::println(std::cerr, "unexpected manifest parse failure: {}", res.error());
        std::abort();
    }
    return std::move(*res);
}

// Independent brute-force rule-saturation reference oracle for multi-package
// feature unification. Repeatedly sweeps every active package/edge/feature
// rule from scratch until an entire pass adds zero new elements.
struct OracleResult {
    std::set<std::string, std::less<>> active_packages;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> enabled;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> active_deps;
};

[[nodiscard]] OracleResult
brute_force_oracle(const std::map<std::string, argo::manifest::Manifest, std::less<>>& packages,
                   const std::string& root, const argo::features::FeatureSelection& sel) {
    // Precompute effective feature tables (including implicit optional-dep features).
    std::map<std::string, std::map<std::string, std::vector<std::string>, std::less<>>, std::less<>>
        eff_feats;
    for (const auto& [pkg, m] : packages) {
        auto ft = m.features;
        std::set<std::string, std::less<>> explicit_dep;
        for (const auto& [_, entries] : ft) {
            for (const auto& e : entries) {
                if (e.starts_with("dep:")) {
                    explicit_dep.insert(e.substr(4));
                }
            }
        }
        for (const auto& d : m.dependencies) {
            if (d.optional && !explicit_dep.contains(d.name) && !ft.contains(d.name)) {
                ft[d.name] = {"dep:" + d.name};
            }
        }
        eff_feats.emplace(pkg, std::move(ft));
    }

    OracleResult out;
    out.active_packages.insert(root);
    if (!sel.no_default_features && eff_feats[root].contains("default")) {
        out.enabled[root].insert("default");
    }
    if (sel.all_features) {
        for (const auto& [f, _] : eff_feats[root]) {
            out.enabled[root].insert(f);
        }
    }
    for (const auto& f : sel.requested_features) {
        out.enabled[root].insert(f);
    }

    bool changed = true;
    while (changed) {
        changed = false;

        // Rule A: Every active package activates all its non-optional dependencies.
        for (const auto& p : out.active_packages) {
            for (const auto& d : packages.at(p).dependencies) {
                if (!d.optional && out.active_deps[p].insert(d.name).second) {
                    changed = true;
                }
            }
        }

        // Rule B: Every active dependency edge activates target package, its default
        // (if default_features), and its explicit edge features.
        for (const auto& p : out.active_packages) {
            for (const auto& d : packages.at(p).dependencies) {
                if (!out.active_deps[p].contains(d.name)) {
                    continue;
                }
                const std::string& q = d.package_name.empty() ? d.name : d.package_name;
                if (out.active_packages.insert(q).second) {
                    changed = true;
                }
                if (d.default_features && eff_feats[q].contains("default")) {
                    if (out.enabled[q].insert("default").second) {
                        changed = true;
                    }
                }
                for (const auto& ef : d.features) {
                    if (out.enabled[q].insert(ef).second) {
                        changed = true;
                    }
                }
            }
        }

        // Rule C: Every enabled feature fires all its actions.
        for (const auto& p : out.active_packages) {
            const auto enabled_copy = out.enabled[p];
            for (const auto& f : enabled_copy) {
                for (const auto& entry : eff_feats[p].at(f)) {
                    if (entry.starts_with("dep:")) {
                        if (out.active_deps[p].insert(entry.substr(4)).second) {
                            changed = true;
                        }
                    } else if (const auto wp = entry.find("?/"); wp != std::string::npos) {
                        const auto dep_alias = entry.substr(0, wp);
                        const auto dep_feat = entry.substr(wp + 2);
                        if (out.active_deps[p].contains(dep_alias)) {
                            const auto it = std::ranges::find_if(
                                packages.at(p).dependencies,
                                [&](const auto& d) { return d.name == dep_alias; });
                            const std::string& q =
                                it->package_name.empty() ? it->name : it->package_name;
                            if (out.enabled[q].insert(dep_feat).second) {
                                changed = true;
                            }
                        }
                    } else if (const auto sp = entry.find('/'); sp != std::string::npos) {
                        const auto dep_alias = entry.substr(0, sp);
                        const auto dep_feat = entry.substr(sp + 1);
                        if (out.active_deps[p].insert(dep_alias).second) {
                            changed = true;
                        }
                        const auto it =
                            std::ranges::find_if(packages.at(p).dependencies, [&](const auto& d) {
                                return d.name == dep_alias;
                            });
                        const std::string& q =
                            it->package_name.empty() ? it->name : it->package_name;
                        if (out.active_packages.insert(q).second) {
                            changed = true;
                        }
                        if (out.enabled[q].insert(dep_feat).second) {
                            changed = true;
                        }
                    } else {
                        if (out.enabled[p].insert(entry).second) {
                            changed = true;
                        }
                    }
                }
            }
        }
    }

    // Ensure every active package has entries in enabled and active_deps maps.
    for (const auto& p : out.active_packages) {
        (void)out.enabled[p];
        (void)out.active_deps[p];
    }
    return out;
}

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::features::canonical_feature_macro;
    using argo::features::feature_define_name;
    using argo::features::FeatureSelection;
    using argo::features::resolve_features;
    using argo::features::validate_package_features;

    // 1. Macro and define name canonicalization
    {
        ctx.expect_eq(canonical_feature_macro("json"), std::string("ARGO_FEATURE_JSON"),
                      "canonical_feature_macro lowercase");
        ctx.expect_eq(feature_define_name("json"), std::string("ARGO_FEATURE_JSON=1"),
                      "feature_define_name simple");
        ctx.expect_eq(feature_define_name("simd-avx2.1"), std::string("ARGO_FEATURE_SIMD_AVX2_1=1"),
                      "feature_define_name sanitizes hyphen and dot");
        ctx.expect_eq(feature_define_name("extra_diag"), std::string("ARGO_FEATURE_EXTRA_DIAG=1"),
                      "feature_define_name preserves underscore");
    }

    // 2. default, --no-default-features, --all-features, explicit, transitive, dep: syntax
    {
        std::map<std::string, argo::manifest::Manifest, std::less<>> pkgs;
        pkgs.emplace("app", must_parse("[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                                       "[features]\n"
                                       "default = [\"a\"]\n"
                                       "a = [\"b\"]\n"
                                       "b = []\n"
                                       "json = [\"dep:simd-json\"]\n"
                                       "extra = [\"a\", \"json\"]\n"
                                       "[dependencies]\n"
                                       "simd-json = { version = \"^1.0\", optional = true }\n"
                                       "opt-implicit = { version = \"^1.0\", optional = true }\n"));
        pkgs.emplace("simd-json",
                     must_parse("[package]\nname = \"simd-json\"\nversion = \"1.0.0\"\n"
                                "[features]\ndefault = [\"avx2\"]\navx2 = []\n"));
        pkgs.emplace("opt-implicit",
                     must_parse("[package]\nname = \"opt-implicit\"\nversion = \"1.0.0\"\n"));

        // 2a. Default features only
        {
            const auto res = resolve_features(pkgs, "app", FeatureSelection{});
            ctx.expect(res.has_value(), "default resolution succeeds");
            if (res) {
                ctx.expect(res->per_pkg_enabled.at("app") ==
                               std::set<std::string, std::less<>>{"a", "b", "default"},
                           "default enables default -> a -> b");
                ctx.expect(res->per_pkg_defines.at("app") ==
                               std::vector<std::string>{"ARGO_FEATURE_A=1", "ARGO_FEATURE_B=1",
                                                        "ARGO_FEATURE_DEFAULT=1"},
                           "default defines sorted");
                ctx.expect(!res->active_packages.contains("simd-json") &&
                               !res->active_packages.contains("opt-implicit"),
                           "inactive optional deps stay inactive");
            }
        }

        // 2b. --no-default-features + explicit json (activates dep:simd-json)
        {
            FeatureSelection sel;
            sel.no_default_features = true;
            sel.requested_features = {"json"};
            const auto res = resolve_features(pkgs, "app", sel);
            ctx.expect(res.has_value(), "no-default + json succeeds");
            if (res) {
                ctx.expect(res->per_pkg_enabled.at("app") ==
                               std::set<std::string, std::less<>>{"json"},
                           "only json enabled on app");
                ctx.expect(res->active_packages.contains("simd-json"),
                           "dep:simd-json activates simd-json");
                ctx.expect(res->per_pkg_enabled.at("simd-json") ==
                               std::set<std::string, std::less<>>{"avx2", "default"},
                           "activated simd-json gets its default features");
            }
        }

        // 2c. Explicit `dep:simd-json` suppresses implicit feature `simd-json` (Cargo 2021+)
        {
            FeatureSelection sel;
            sel.requested_features = {"simd-json"};
            const auto res = resolve_features(pkgs, "app", sel);
            ctx.expect(!res.has_value(), "requesting suppressed implicit feature simd-json fails");
        }

        // 2d. Implicit optional-dep feature `opt-implicit` IS synthesized when dep: not used
        {
            FeatureSelection sel;
            sel.no_default_features = true;
            sel.requested_features = {"opt-implicit"};
            const auto res = resolve_features(pkgs, "app", sel);
            ctx.expect(res.has_value(), "implicit optional-dep feature resolves");
            if (res) {
                ctx.expect(res->active_packages.contains("opt-implicit"),
                           "opt-implicit package activated");
                ctx.expect(res->per_pkg_enabled.at("app").contains("opt-implicit"),
                           "implicit feature recorded in enabled set");
            }
        }

        // 2e. --all-features enables everything including all optional deps
        {
            FeatureSelection sel;
            sel.all_features = true;
            sel.no_default_features = true;
            const auto res = resolve_features(pkgs, "app", sel);
            ctx.expect(res.has_value(), "--all-features succeeds");
            if (res) {
                ctx.expect(res->active_packages.contains("simd-json") &&
                               res->active_packages.contains("opt-implicit"),
                           "--all-features activates all optional deps");
                ctx.expect(res->per_pkg_enabled.at("app").contains("extra") &&
                               res->per_pkg_enabled.at("app").contains("json"),
                           "--all-features enables all declared features");
            }
        }
    }

    // 3. Additive diamond unification + dep/feat + weak dep?/feat + package rename
    {
        std::map<std::string, argo::manifest::Manifest, std::less<>> pkgs;
        pkgs.emplace("root", must_parse("[package]\nname = \"root\"\nversion = \"0.1.0\"\n"
                                        "[features]\n"
                                        "weak-diag = [\"opt-net?/verbose\"]\n"
                                        "enable-net = [\"dep:opt-net\"]\n"
                                        "net-tls = [\"opt-net/tls\"]\n"
                                        "[dependencies]\n"
                                        "mid-a = { path = \"../mid-a\" }\n"
                                        "mid-b = { path = \"../mid-b\" }\n"
                                        "opt-net = { package = \"net-core\", version = \"^1.0\", "
                                        "optional = true, default-features = false }\n"));
        pkgs.emplace("mid-a", must_parse("[package]\nname = \"mid-a\"\nversion = \"0.1.0\"\n"
                                         "[dependencies]\n"
                                         "shared = { version = \"^1.0\", default-features = false, "
                                         "features = [\"feat-x\"] }\n"));
        pkgs.emplace("mid-b",
                     must_parse("[package]\nname = \"mid-b\"\nversion = \"0.1.0\"\n"
                                "[dependencies]\n"
                                "shared = { version = \"^1.0\", features = [\"feat-y\"] }\n"));
        pkgs.emplace("shared", must_parse("[package]\nname = \"shared\"\nversion = \"1.0.0\"\n"
                                          "[features]\n"
                                          "default = [\"std-io\"]\n"
                                          "std-io = []\n"
                                          "feat-x = []\n"
                                          "feat-y = []\n"));
        pkgs.emplace("net-core", must_parse("[package]\nname = \"net-core\"\nversion = \"1.0.0\"\n"
                                            "[features]\n"
                                            "default = [\"ipv4\"]\n"
                                            "ipv4 = []\n"
                                            "tls = []\n"
                                            "verbose = []\n"));

        // 3a. Diamond unification + weak dep?/feat WITHOUT enabling opt-net
        {
            FeatureSelection sel;
            sel.requested_features = {"weak-diag"};
            const auto res = resolve_features(pkgs, "root", sel);
            ctx.expect(res.has_value(), "diamond + inactive weak-diag succeeds");
            if (res) {
                ctx.expect(
                    res->per_pkg_enabled.at("shared") ==
                        std::set<std::string, std::less<>>{"default", "feat-x", "feat-y", "std-io"},
                    "diamond unifies shared features additively");
                ctx.expect(!res->active_packages.contains("net-core"),
                           "weak dep?/feat does NOT activate inactive optional dep");
            }
        }

        // 3b. Weak dep?/feat WITH dep:opt-net (weak requested BEFORE dep activation!)
        {
            FeatureSelection sel;
            sel.requested_features = {"weak-diag", "enable-net"};
            const auto res = resolve_features(pkgs, "root", sel);
            ctx.expect(res.has_value(), "weak-diag + enable-net succeeds");
            if (res) {
                ctx.expect(res->active_packages.contains("net-core"),
                           "renamed optional dep net-core activated");
                ctx.expect(res->per_pkg_enabled.at("net-core") ==
                               std::set<std::string, std::less<>>{"verbose"},
                           "deferred weak dep?/feat fires once dep activates (and respects "
                           "default-features=false)");
            }
        }

        // 3c. Strong dep/feat activates optional dep AND enables target feature
        {
            FeatureSelection sel;
            sel.requested_features = {"net-tls", "weak-diag"};
            const auto res = resolve_features(pkgs, "root", sel);
            ctx.expect(res.has_value(), "net-tls + weak-diag succeeds");
            if (res) {
                ctx.expect(res->per_pkg_enabled.at("net-core") ==
                               std::set<std::string, std::less<>>{"tls", "verbose"},
                           "dep/feat activates dep and enables tls + weak verbose");
            }
        }
    }

    // 4. 3-color DFS cycle detection & validation errors
    {
        // Self-cycle: a -> a
        const auto self_cyc = must_parse("[package]\nname = \"cyc1\"\nversion = \"0.1.0\"\n"
                                         "[features]\na = [\"a\"]\n");
        const auto r1 = validate_package_features(self_cyc);
        ctx.expect(!r1.has_value() && r1.error().find("a -> a") != std::string::npos,
                   "self-cycle rejected with path 'a -> a'");

        // 2-cycle: a -> b -> a
        const auto two_cyc = must_parse("[package]\nname = \"cyc2\"\nversion = \"0.1.0\"\n"
                                        "[features]\na = [\"b\"]\nb = [\"a\"]\n");
        const auto r2 = validate_package_features(two_cyc);
        ctx.expect(!r2.has_value() && r2.error().find("a -> b -> a") != std::string::npos,
                   "2-cycle rejected with path 'a -> b -> a'");

        // 3-cycle: x -> y -> z -> x
        const auto three_cyc =
            must_parse("[package]\nname = \"cyc3\"\nversion = \"0.1.0\"\n"
                       "[features]\nentry = [\"x\"]\nx = [\"y\"]\ny = [\"z\"]\nz = [\"x\"]\n");
        const auto r3 = validate_package_features(three_cyc);
        ctx.expect(!r3.has_value() && r3.error().find("cycle") != std::string::npos,
                   "3-cycle rejected");

        // Unknown local feature reference
        const auto bad_local = must_parse("[package]\nname = \"u1\"\nversion = \"0.1.0\"\n"
                                          "[features]\na = [\"missing\"]\n");
        ctx.expect(!validate_package_features(bad_local).has_value(),
                   "unknown local feature ref rejected");

        // dep: on non-optional dependency
        const auto bad_dep = must_parse("[package]\nname = \"u2\"\nversion = \"0.1.0\"\n"
                                        "[features]\na = [\"dep:req\"]\n"
                                        "[dependencies]\nreq = \"^1.0\"\n");
        ctx.expect(!validate_package_features(bad_dep).has_value(),
                   "dep: on non-optional dependency rejected");

        // Unknown requested feature at resolve time
        std::map<std::string, argo::manifest::Manifest, std::less<>> single;
        single.emplace("pkg", must_parse("[package]\nname = \"pkg\"\nversion = \"0.1.0\"\n"
                                         "[features]\nknown = []\n"));
        FeatureSelection bad_sel;
        bad_sel.requested_features = {"nope"};
        ctx.expect(!resolve_features(single, "pkg", bad_sel).has_value(),
                   "unknown requested feature fails fast");

        // Unknown dep/feat target feature
        std::map<std::string, argo::manifest::Manifest, std::less<>> bad_target;
        bad_target.emplace("root", must_parse("[package]\nname = \"root\"\nversion = \"0.1.0\"\n"
                                              "[features]\nf = [\"child/no-such\"]\n"
                                              "[dependencies]\nchild = \"^1.0\"\n"));
        bad_target.emplace("child",
                           must_parse("[package]\nname = \"child\"\nversion = \"1.0.0\"\n"));
        FeatureSelection sel_f;
        sel_f.requested_features = {"f"};
        ctx.expect(!resolve_features(bad_target, "root", sel_f).has_value(),
                   "dep/feat targeting unknown child feature fails");
    }

    // 5. Differential fuzz test against independent brute-force oracle (200 random graphs!)
    {
        std::mt19937 rng(0xA460F04U);
        std::size_t oracle_matches = 0;

        for (int trial = 0; trial < 200; ++trial) {
            const int n_pkgs = 3 + static_cast<int>(rng() % 5); // 3..7 packages (DAG p0 -> p_{>i})
            std::map<std::string, argo::manifest::Manifest, std::less<>> pkgs;

            // Assign 2..4 features per package (f0..f{k-1}, sometimes "default").
            std::vector<std::vector<std::string>> pkg_feat_names(static_cast<std::size_t>(n_pkgs));
            for (int i = 0; i < n_pkgs; ++i) {
                auto& fns = pkg_feat_names[static_cast<std::size_t>(i)];
                if (rng() % 2 == 0) {
                    fns.push_back("default");
                }
                const int nf = 2 + static_cast<int>(rng() % 3);
                for (int j = 0; j < nf; ++j) {
                    fns.push_back(std::format("f{}-{}", i, j));
                }
            }

            // Build manifests in reverse order so dependencies are strictly acyclic (i -> j > i).
            for (int i = 0; i < n_pkgs; ++i) {
                argo::manifest::Manifest m;
                m.package.name = std::format("p{}", i);
                m.package.version = "0.1.0";
                m.package.edition = "23";

                std::vector<int> dep_indices;
                for (int j = i + 1; j < n_pkgs; ++j) {
                    if (rng() % 2 == 0 || (i == 0 && j == 1)) {
                        argo::manifest::Dependency d;
                        d.name = std::format("p{}", j);
                        d.kind = argo::manifest::DependencyKind::Registry;
                        d.version_req = "^1.0";
                        d.optional = (rng() % 2 == 0);
                        d.default_features = (rng() % 2 == 0);
                        const auto& target_feats = pkg_feat_names[static_cast<std::size_t>(j)];
                        if (!target_feats.empty() && rng() % 3 == 0) {
                            d.features.push_back(target_feats[rng() % target_feats.size()]);
                        }
                        m.dependencies.push_back(std::move(d));
                        dep_indices.push_back(j);
                    }
                }

                const auto& fns = pkg_feat_names[static_cast<std::size_t>(i)];
                for (std::size_t fi = 0; fi < fns.size(); ++fi) {
                    std::vector<std::string> entries;
                    const int n_entries = static_cast<int>(rng() % 3);
                    for (int e = 0; e < n_entries; ++e) {
                        const int kind = static_cast<int>(rng() % 4);
                        if (kind == 0 && fi + 1 < fns.size()) {
                            // Strictly forward local edge guarantees acyclic feature graph.
                            const auto target_idx = fi + 1 + (rng() % (fns.size() - fi - 1));
                            entries.push_back(fns[target_idx]);
                        } else if (!dep_indices.empty()) {
                            const auto dep_idx = rng() % m.dependencies.size();
                            const auto& dep = m.dependencies[dep_idx];
                            const int target_pkg_idx = dep_indices[dep_idx];
                            const auto& tf =
                                pkg_feat_names[static_cast<std::size_t>(target_pkg_idx)];
                            if (kind == 1 && dep.optional) {
                                entries.push_back("dep:" + dep.name);
                            } else if (kind == 2 && !tf.empty()) {
                                entries.push_back(dep.name + "/" + tf[rng() % tf.size()]);
                            } else if (kind == 3 && !tf.empty()) {
                                entries.push_back(dep.name + "?/" + tf[rng() % tf.size()]);
                            }
                        }
                    }
                    m.features.emplace(fns[fi], std::move(entries));
                }

                pkgs.emplace(m.package.name, std::move(m));
            }

            FeatureSelection sel;
            sel.no_default_features = (rng() % 2 == 0);
            sel.all_features = (rng() % 5 == 0);
            const auto& root_feats = pkg_feat_names[0];
            for (const auto& rf : root_feats) {
                if (rng() % 3 == 0) {
                    sel.requested_features.push_back(rf);
                }
            }

            const auto actual = resolve_features(pkgs, "p0", sel);
            const auto expected = brute_force_oracle(pkgs, "p0", sel);

            const bool ok = actual.has_value() &&
                            actual->active_packages == expected.active_packages &&
                            actual->per_pkg_enabled == expected.enabled &&
                            actual->per_pkg_active_deps == expected.active_deps;
            if (ok) {
                ++oracle_matches;
            }
        }

        ctx.expect_eq(oracle_matches, std::size_t{200},
                      "all 200 random multi-package graphs match brute-force reference oracle");
    }

    return ctx.summary();
}
