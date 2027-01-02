import std;
import argo.test;
import argo.toml;
import argo.manifest;

int main() {
    argo::test::Context ctx;

    // 1. Basic Argo.toml with comments, strings, ints, bools, dotted tables, and CRLF
    {
        constexpr std::string_view kSample =
            "# top-level comment\r\n"
            "\r\n"
            "[package]\r\n"
            "name = \"demo\" # inline comment\r\n"
            "version = \"0.1.0\"\r\n"
            "edition = \"23\"\r\n"
            "note = \"c++ #23 \\\"rocks\\\"\\nline2\\t\\\\end\"\r\n"
            "\r\n"
            "[profile.dev]\r\n"
            "opt_level = 0\r\n"
            "debug = true\r\n"
            "offset = -42\r\n"
            "\r\n"
            "[profile.release]\r\n"
            "opt_level = 3\r\n"
            "debug = false\r\n";

        const auto res = argo::toml::parse(kSample);
        ctx.expect(res.has_value(), "valid TOML parses cleanly");
        if (res) {
            ctx.expect(res->get_table("package") != nullptr, "[package] table exists");
            ctx.expect(res->get_table("missing") == nullptr, "missing table returns nullptr");

            ctx.expect(res->get_string("package", "name") == "demo", "package.name == demo");
            ctx.expect(res->get_string("package", "version") == "0.1.0",
                       "package.version == 0.1.0");
            ctx.expect(res->get_string("package", "edition") == "23", "package.edition == 23");
            ctx.expect(res->get_string("package", "note") == "c++ #23 \"rocks\"\nline2\t\\end",
                       "string keeps # inside quotes and unescapes \\\" \\n \\t \\\\");

            ctx.expect(res->get_int("profile.dev", "opt_level") == 0, "dev opt_level == 0");
            ctx.expect(res->get_bool("profile.dev", "debug") == true, "dev debug == true");
            ctx.expect(res->get_int("profile.dev", "offset") == -42, "negative int parses");

            ctx.expect(res->get_int("profile.release", "opt_level") == 3, "release opt_level == 3");
            ctx.expect(res->get_bool("profile.release", "debug") == false,
                       "release debug == false");

            // Type mismatch returns std::nullopt
            ctx.expect(!res->get_int("package", "name").has_value(),
                       "get_int on string returns nullopt");
            ctx.expect(!res->get_bool("profile.dev", "opt_level").has_value(),
                       "get_bool on int returns nullopt");
            ctx.expect(!res->get_string("profile.dev", "debug").has_value(),
                       "get_string on bool returns nullopt");
            ctx.expect(!res->get_double("profile.dev", "opt_level").has_value(),
                       "get_double on int returns nullopt");
        }
    }

    // 2. Root-level keys (before any [table]) and empty document
    {
        const auto empty_res = argo::toml::parse("   \n# only comments\n");
        ctx.expect(empty_res.has_value(), "comment-only document is valid");

        const auto root_res = argo::toml::parse("flag = true\ncount = 7\n");
        ctx.expect(root_res.has_value(), "root keys without section parse");
        if (root_res) {
            ctx.expect(root_res->get_bool("", "flag") == true, "root bool key");
            ctx.expect(root_res->get_int("", "count") == 7, "root int key");
        }
    }

    // 3. Inline tables (`{ path = "../foo", count = 2, ok = true }`)
    {
        constexpr std::string_view kInline =
            "[dependencies]\n"
            "math = { path = \"../math_lib\" }\n"
            "tricky = { path = \"dir,with,commas\", enabled = true, rev = 7 }\n"
            "empty = {}\n";
        const auto res = argo::toml::parse(kInline);
        ctx.expect(res.has_value(), "TOML with inline tables parses cleanly");
        if (res) {
            const auto* math = res->get_inline_table("dependencies", "math");
            ctx.expect(math != nullptr, "dependencies.math is an inline table");
            if (math) {
                const auto it = math->find("path");
                ctx.expect(it != math->end() && std::get_if<std::string>(&it->second) != nullptr &&
                               *std::get_if<std::string>(&it->second) == "../math_lib",
                           "math.path == ../math_lib");
            }

            const auto* tricky = res->get_inline_table("dependencies", "tricky");
            ctx.expect(tricky != nullptr && tricky->size() == 3,
                       "tricky inline table keeps commas inside quotes and has 3 fields");
            if (tricky && tricky->contains("path")) {
                const auto* p = std::get_if<std::string>(&tricky->at("path"));
                ctx.expect(p != nullptr && *p == "dir,with,commas",
                           "tricky.path preserves commas inside quotes");
            }

            const auto* empty = res->get_inline_table("dependencies", "empty");
            ctx.expect(empty != nullptr && empty->empty(), "empty inline table {} is valid");
        }
    }

    // 4. Syntax and semantic errors (must include line numbers)
    {
        const auto expect_err = [&ctx](std::string_view input, std::string_view expected_line,
                                       std::string_view label) {
            const auto res = argo::toml::parse(input);
            ctx.expect(!res.has_value(), label);
            if (!res) {
                ctx.expect(res.error().contains(expected_line), label);
            }
        };

        expect_err("[package\nname = \"a\"\n", "line 1", "unclosed table header fails on line 1");
        expect_err("[]\n", "line 1", "empty table header fails");
        expect_err("[a..b]\n", "line 1", "malformed dotted table fails");
        expect_err("[package]\n[package]\n", "line 2", "duplicate table header fails on line 2");
        expect_err("[package]\nno_equals_here\n", "line 2", "missing '=' fails on line 2");
        expect_err("[package]\n= \"v\"\n", "line 2", "empty key fails on line 2");
        expect_err("[package]\nbad key = \"v\"\n", "line 2", "space in bare key fails");
        expect_err("[package]\na = 1\na = 2\n", "line 3", "duplicate key fails on line 3");
        expect_err("[package]\na = \n", "line 2", "missing value fails on line 2");
        expect_err("[package]\na = bareword\n", "line 2", "unquoted string fails on line 2");
        expect_err("[package]\na = 12abc\n", "line 2", "partial integer fails on line 2");
        expect_err("[package]\na = \"unterminated\n", "line 2", "unterminated string fails");
        expect_err("[dependencies]\nfoo = { path = \"../a\"\n", "line 2",
                   "unclosed inline table fails");
        expect_err("[dependencies]\nfoo = { path = \"../a\", }\n", "line 2",
                   "trailing comma in inline table fails");
        expect_err("[dependencies]\nfoo = { path = \"a\", path = \"b\" }\n", "line 2",
                   "duplicate key in inline table fails");
        expect_err("[build]\nflags = [\"-Wall\"\n", "line 2", "unclosed array fails");
    }

    // 4b. Integer arrays parse as general Array while get_string_array returns nullptr
    {
        const auto res = argo::toml::parse("[build]\nflags = [123]\n");
        ctx.expect(res.has_value(), "integer array flags = [123] parses cleanly");
        if (res) {
            ctx.expect(res->get_string_array("build", "flags") == nullptr,
                       "get_string_array returns nullptr for integer array");
            const auto* arr = res->get_array("build", "flags");
            ctx.expect(arr != nullptr && arr->size() == 1,
                       "get_array returns 1-element integer array");
            if (arr && arr->size() == 1) {
                ctx.expect((*arr)[0].as_int() == 123, "flags[0] == 123");
            }
        }
    }

    // 5. String arrays (empty, multi-item, trailing comma, quoted comma)
    {
        const auto doc = argo::toml::parse("[build]\n"
                                           "empty = []\n"
                                           "flags = [\"-Wall\", \"-Wextra\", \"-DMSG=a,b\",]\n");
        ctx.expect(doc.has_value(), "string arrays parse cleanly");
        if (doc) {
            const auto* empty = doc->get_string_array("build", "empty");
            ctx.expect(empty != nullptr && empty->empty(), "empty array has size 0");
            const auto* empty_gen = doc->get_array("build", "empty");
            ctx.expect(empty_gen != nullptr && empty_gen->empty(),
                       "empty array also accessible via get_array");

            const auto* flags = doc->get_string_array("build", "flags");
            ctx.expect(flags != nullptr && flags->size() == 3, "flags array has 3 elements");
            if (flags && flags->size() == 3) {
                ctx.expect_eq((*flags)[0], std::string("-Wall"), "flags[0]");
                ctx.expect_eq((*flags)[1], std::string("-Wextra"), "flags[1]");
                ctx.expect_eq((*flags)[2], std::string("-DMSG=a,b"), "flags[2] keeps comma");
            }

            const auto* flags_gen = doc->get_array("build", "flags");
            ctx.expect(flags_gen != nullptr && flags_gen->size() == 3,
                       "string array also accessible via get_array");
        }
    }

    // 6. Quoted keys, dotted keys, and implicit super-table reopening
    {
        constexpr std::string_view kKeys = "a.b = 1\n"
                                           "a.c = 2\n"
                                           "\"quoted.key\" = \"yes\"\n"
                                           "'literal key' = true\n"
                                           "\"\" = \"empty-key\"\n"
                                           "site.\"google.com\" = 42\n"
                                           "\n"
                                           "[sub.leaf]\n"
                                           "val = 10\n"
                                           "\n"
                                           "[sub]\n"
                                           "parent_val = 20\n"
                                           "nested.deep = \"ok\"\n";

        const auto doc = argo::toml::parse(kKeys);
        ctx.expect(doc.has_value(), "quoted keys, dotted keys, and super-tables parse cleanly");
        if (doc) {
            ctx.expect(doc->get_int("a", "b") == 1, "dotted key a.b == 1");
            ctx.expect(doc->get_int("a", "c") == 2, "dotted key a.c == 2");
            ctx.expect(doc->get_string("", "quoted.key") == "yes", "double-quoted key with dot");
            ctx.expect(doc->get_bool("", "literal key") == true, "single-quoted key with space");
            ctx.expect(doc->get_string("", "") == "empty-key", "empty quoted key");
            ctx.expect(doc->get_int("site", "google.com") == 42, "mixed bare + quoted dotted key");
            ctx.expect(doc->get_int("sub.leaf", "val") == 10, "sub.leaf.val == 10");
            ctx.expect(doc->get_int("sub", "parent_val") == 20, "reopened implicit super-table");
            ctx.expect(doc->get_string("sub.nested", "deep") == "ok", "dotted key inside section");
        }
    }

    // 7. All 4 TOML 1.0 string types and full escape sequences
    {
        constexpr std::string_view kStrings = "[strings]\n"
                                              "escapes = \"\\b\\t\\n\\f\\r\\\"\\\\\"\n"
                                              "unicode = \"\\u0041\\u03B1\\u4E2D\\U0001F680\"\n"
                                              "literal = 'C:\\Data\\demo\\file \"raw\"'\n"
                                              "empty_lit = ''\n"
                                              "ml_basic = \"\"\"\n"
                                              "line1\n"
                                              "line2 with \"quotes\" and \"\"two\"\"\"\"\"\n"
                                              "ml_trim = \"\"\"\n"
                                              "The quick brown \\\n"
                                              "    fox jumps over \\\n"
                                              "    the lazy dog.\"\"\"\n"
                                              "ml_lit = '''\n"
                                              "raw \\n \\t [not_a_section]\n"
                                              "quoted '' and ''''\n"
                                              "ml_lit_end = '''hello'''\n";

        const auto doc = argo::toml::parse(kStrings);
        ctx.expect(doc.has_value(), "all 4 TOML string types parse cleanly");
        if (doc) {
            ctx.expect_eq(std::string(*doc->get_string("strings", "escapes")),
                          std::string("\b\t\n\f\r\"\\"), "basic string escapes");
            ctx.expect_eq(std::string(*doc->get_string("strings", "unicode")),
                          std::string("A\xCE\xB1\xE4\xB8\xAD\xF0\x9F\x9A\x80"),
                          "\\uXXXX and \\UXXXXXXXX UTF-8 encoding");
            ctx.expect_eq(std::string(*doc->get_string("strings", "literal")),
                          std::string("C:\\Data\\demo\\file \"raw\""),
                          "literal string preserves backslashes");
            ctx.expect_eq(std::string(*doc->get_string("strings", "empty_lit")), std::string(""),
                          "empty literal string");
            ctx.expect_eq(
                std::string(*doc->get_string("strings", "ml_basic")),
                std::string("line1\nline2 with \"quotes\" and \"\"two\"\""),
                "multiline basic string trims opening newline & handles 5 closing quotes");
            ctx.expect_eq(std::string(*doc->get_string("strings", "ml_trim")),
                          std::string("The quick brown fox jumps over the lazy dog."),
                          "multiline basic string line-ending backslash trims whitespace");
            ctx.expect_eq(std::string(*doc->get_string("strings", "ml_lit")),
                          std::string("raw \\n \\t [not_a_section]\nquoted '' and '"),
                          "multiline literal string preserves escapes & handles 4 closing quotes");
            ctx.expect_eq(std::string(*doc->get_string("strings", "ml_lit_end")),
                          std::string("hello"), "single-line multiline literal string");
        }
    }

    // 8. Integers (underscores, hex, octal, binary) and IEEE-754 floats
    {
        constexpr std::string_view kNumbers = "[nums]\n"
                                              "dec = 1_000_000\n"
                                              "pos = +42\n"
                                              "neg = -1_2_3\n"
                                              "zero = -0\n"
                                              "hex = 0xdead_beef\n"
                                              "oct = 0o755\n"
                                              "bin = 0b1101_0110\n"
                                              "flt = 1.5\n"
                                              "flt_sep = +3.1415_9265\n"
                                              "sci = 1e-3\n"
                                              "sci_pos = 5E+2\n"
                                              "sci_zero = 1e06\n"
                                              "pos_inf = inf\n"
                                              "plus_inf = +inf\n"
                                              "neg_inf = -inf\n"
                                              "not_num = nan\n"
                                              "neg_nan = -nan\n";

        const auto doc = argo::toml::parse(kNumbers);
        ctx.expect(doc.has_value(), "multi-base ints and IEEE-754 floats parse cleanly");
        if (doc) {
            ctx.expect(doc->get_int("nums", "dec") == 1000000, "decimal with underscores");
            ctx.expect(doc->get_int("nums", "pos") == 42, "positive signed int");
            ctx.expect(doc->get_int("nums", "neg") == -123, "negative int with underscores");
            ctx.expect(doc->get_int("nums", "zero") == 0, "-0 parses as 0");
            ctx.expect(doc->get_int("nums", "hex") == 0xdeadbeefLL, "hex int");
            ctx.expect(doc->get_int("nums", "oct") == 0755, "octal int");
            ctx.expect(doc->get_int("nums", "bin") == 0b11010110, "binary int");

            const auto flt = doc->get_double("nums", "flt");
            ctx.expect(flt.has_value() && std::abs(*flt - 1.5) < 1e-12, "flt == 1.5");
            ctx.expect(!doc->get_int("nums", "flt").has_value(),
                       "get_int on float returns nullopt");

            const auto flt_sep = doc->get_double("nums", "flt_sep");
            ctx.expect(flt_sep.has_value() && std::abs(*flt_sep - 3.14159265) < 1e-12,
                       "flt_sep == 3.14159265");
            const auto sci = doc->get_double("nums", "sci");
            ctx.expect(sci.has_value() && std::abs(*sci - 0.001) < 1e-12, "1e-3 == 0.001");
            const auto sci_pos = doc->get_double("nums", "sci_pos");
            ctx.expect(sci_pos.has_value() && std::abs(*sci_pos - 500.0) < 1e-12, "5E+2 == 500");
            const auto sci_zero = doc->get_double("nums", "sci_zero");
            ctx.expect(sci_zero.has_value() && std::abs(*sci_zero - 1e6) < 1e-6, "1e06 == 1e6");

            const auto pos_inf = doc->get_double("nums", "pos_inf");
            ctx.expect(pos_inf.has_value() && std::isinf(*pos_inf) && *pos_inf > 0, "inf");
            const auto plus_inf = doc->get_double("nums", "plus_inf");
            ctx.expect(plus_inf.has_value() && std::isinf(*plus_inf) && *plus_inf > 0, "+inf");
            const auto neg_inf = doc->get_double("nums", "neg_inf");
            ctx.expect(neg_inf.has_value() && std::isinf(*neg_inf) && *neg_inf < 0, "-inf");
            const auto not_num = doc->get_double("nums", "not_num");
            ctx.expect(not_num.has_value() && std::isnan(*not_num), "nan");
            const auto neg_nan = doc->get_double("nums", "neg_nan");
            ctx.expect(neg_nan.has_value() && std::isnan(*neg_nan), "-nan");
        }

        // Int64 boundaries and std::visit compatibility
        const auto bounds = argo::toml::parse("min_i = -9223372036854775808\n"
                                              "max_i = 9223372036854775807\n"
                                              "max_hex = 0x7fff_ffff_ffff_ffff\n"
                                              "zero_f = 0.0\n");
        ctx.expect(bounds.has_value(), "int64 min/max and 0.0 parse cleanly");
        if (bounds) {
            ctx.expect(bounds->get_int("", "min_i") == std::numeric_limits<std::int64_t>::min(),
                       "int64 min");
            ctx.expect(bounds->get_int("", "max_i") == std::numeric_limits<std::int64_t>::max(),
                       "int64 max");
            ctx.expect(bounds->get_int("", "max_hex") == std::numeric_limits<std::int64_t>::max(),
                       "hex int64 max");
            const auto* v = bounds->get_value("", "zero_f");
            ctx.expect(v != nullptr, "get_value finds zero_f");
            if (v) {
                const bool visited_double = std::visit(
                    [](const auto& inner) {
                        return std::is_same_v<std::decay_t<decltype(inner)>, double>;
                    },
                    *v);
                ctx.expect(visited_double, "std::visit works on derived argo::toml::Value");
            }
        }
    }

    // 9. Multi-line arrays (comments & trailing commas) and nested inline tables
    {
        constexpr std::string_view kNested =
            "[complex]\n"
            "deps = [\n"
            "    # first item\n"
            "    \"bar 0.4.1\", # inline comment\n"
            "    \"baz 2.0.0\",\n"
            "]\n"
            "mixed = [1, \"two\", true, 3.5, [4, 5]]\n"
            "nested = { a = { b = 1 }, arr = [\"x\"], c.d = true }\n";

        const auto doc = argo::toml::parse(kNested);
        ctx.expect(doc.has_value(), "multiline arrays and nested inline tables parse cleanly");
        if (doc) {
            const auto* deps = doc->get_string_array("complex", "deps");
            ctx.expect(deps != nullptr && deps->size() == 2,
                       "multiline string array has 2 entries");
            if (deps && deps->size() == 2) {
                ctx.expect_eq((*deps)[0], std::string("bar 0.4.1"), "deps[0]");
                ctx.expect_eq((*deps)[1], std::string("baz 2.0.0"), "deps[1]");
            }

            ctx.expect(doc->get_string_array("complex", "mixed") == nullptr,
                       "mixed array is not a StringArray");
            const auto* mixed = doc->get_array("complex", "mixed");
            ctx.expect(mixed != nullptr && mixed->size() == 5, "mixed array has 5 elements");
            if (mixed && mixed->size() == 5) {
                ctx.expect((*mixed)[0].as_int() == 1, "mixed[0] == 1");
                ctx.expect((*mixed)[1].as_string() == "two", "mixed[1] == two");
                ctx.expect((*mixed)[2].as_bool() == true, "mixed[2] == true");
                ctx.expect((*mixed)[3].as_double().has_value(), "mixed[3] is double");
                const auto* inner = (*mixed)[4].as_array();
                ctx.expect(inner != nullptr && inner->size() == 2 && (*inner)[1].as_int() == 5,
                           "mixed[4] is [4, 5]");
            }

            const auto* nested = doc->get_inline_table("complex", "nested");
            ctx.expect(nested != nullptr, "nested inline table exists");
            if (nested) {
                const auto* a = nested->at("a").as_table();
                ctx.expect(a != nullptr && a->at("b").as_int() == 1, "nested.a.b == 1");
                const auto* arr = nested->at("arr").as_string_array();
                ctx.expect(arr != nullptr && arr->size() == 1 && (*arr)[0] == "x",
                           "nested.arr == [\"x\"]");
                const auto* c = nested->at("c").as_table();
                ctx.expect(c != nullptr && c->at("d").as_bool() == true,
                           "dotted key inside inline table nested.c.d == true");
            }
        }
    }

    // 10. Arrays of tables (`[[package]]`, `[[bin]]`, `[[example]]`, `[[bench]]`, nested)
    {
        constexpr std::string_view kAot = "version = 1\n"
                                          "\n"
                                          "[[package]]\n"
                                          "name = \"foo\"\n"
                                          "version = \"1.2.3\"\n"
                                          "dependencies = [\n"
                                          "    \"bar 0.4.1\",\n"
                                          "]\n"
                                          "\n"
                                          "[[package]]\n"
                                          "name = \"bar\"\n"
                                          "version = \"0.4.1\"\n"
                                          "\n"
                                          "[[bin]]\n"
                                          "name = \"cli\"\n"
                                          "path = \"src/cli.cpp\"\n"
                                          "\n"
                                          "[[fruits]]\n"
                                          "name = \"apple\"\n"
                                          "\n"
                                          "[fruits.physical]\n"
                                          "color = \"red\"\n"
                                          "\n"
                                          "[[fruits.varieties]]\n"
                                          "name = \"red delicious\"\n"
                                          "\n"
                                          "[[fruits.varieties]]\n"
                                          "name = \"granny smith\"\n"
                                          "\n"
                                          "[[fruits]]\n"
                                          "name = \"banana\"\n";

        const auto doc = argo::toml::parse(kAot);
        ctx.expect(doc.has_value(), "arrays of tables and nested subtables parse cleanly");
        if (doc) {
            ctx.expect(doc->get_int("", "version") == 1, "root version == 1");
            const auto* pkgs = doc->get_table_array("package");
            ctx.expect(pkgs != nullptr && pkgs->size() == 2, "2 [[package]] entries");
            if (pkgs && pkgs->size() == 2) {
                ctx.expect((*pkgs)[0].at("name").as_string() == "foo", "package[0].name == foo");
                const auto* deps = (*pkgs)[0].at("dependencies").as_string_array();
                ctx.expect(deps != nullptr && deps->size() == 1 && (*deps)[0] == "bar 0.4.1",
                           "package[0].dependencies");
                ctx.expect((*pkgs)[1].at("name").as_string() == "bar", "package[1].name == bar");
            }

            const auto* bins = doc->get_table_array("bin");
            ctx.expect(bins != nullptr && bins->size() == 1, "1 [[bin]] entry");

            // Dotted array of tables via both get_table_array overloads
            const auto dotted_aot = argo::toml::parse("[[a.b]]\nx = 1\n[[a.b]]\nx = 2\n");
            ctx.expect(dotted_aot.has_value(), "dotted [[a.b]] parses cleanly");
            if (dotted_aot) {
                const auto* ab1 = dotted_aot->get_table_array("a.b");
                const auto* ab2 = dotted_aot->get_table_array("a", "b");
                ctx.expect(ab1 != nullptr && ab1->size() == 2, "get_table_array(\"a.b\")");
                ctx.expect(ab2 != nullptr && ab2->size() == 2, "get_table_array(\"a\", \"b\")");
            }

            const auto* fruits = doc->get_table_array("fruits");
            ctx.expect(fruits != nullptr && fruits->size() == 2, "2 [[fruits]] entries");
            if (fruits && fruits->size() == 2) {
                const auto* phys = (*fruits)[0].at("physical").as_table();
                ctx.expect(phys != nullptr && phys->at("color").as_string() == "red",
                           "fruits[0].physical.color == red");
                const auto* vars = (*fruits)[0].at("varieties").as_table_array();
                ctx.expect(vars != nullptr && vars->size() == 2, "fruits[0] has 2 varieties");
                if (vars && vars->size() == 2) {
                    ctx.expect((*vars)[0].at("name").as_string() == "red delicious",
                               "varieties[0]");
                    ctx.expect((*vars)[1].at("name").as_string() == "granny smith", "varieties[1]");
                }
                ctx.expect((*fruits)[1].at("name").as_string() == "banana", "fruits[1] == banana");
                ctx.expect(!(*fruits)[1].contains("physical"),
                           "fruits[1] does not inherit fruits[0] subtable");
            }
        }
    }

    // 11. Additional TOML 1.0 negative / adversarial error tests
    {
        const auto expect_err = [&ctx](std::string_view input, std::string_view expected_line,
                                       std::string_view label) {
            const auto res = argo::toml::parse(input);
            ctx.expect(!res.has_value(), label);
            if (!res) {
                ctx.expect(res.error().contains(expected_line), label);
            }
        };

        expect_err("a = \"\\x\"\n", "line 1", "unknown escape rejected");
        expect_err("a = \"\\u123\"\n", "line 1", "short \\u escape rejected");
        expect_err("a = \"\\uD800\"\n", "line 1", "surrogate code point rejected");
        expect_err("a = \"\\U00110000\"\n", "line 1", "out-of-range code point rejected");
        expect_err("a = 01\n", "line 1", "leading zero decimal int rejected");
        expect_err("a = 1__2\n", "line 1", "double underscore int rejected");
        expect_err("a = 1_\n", "line 1", "trailing underscore int rejected");
        expect_err("a = _1\n", "line 1", "leading underscore int rejected");
        expect_err("a = 0x\n", "line 1", "empty hex int rejected");
        expect_err("a = 0x_1\n", "line 1", "leading underscore hex rejected");
        expect_err("a = +0x1\n", "line 1", "signed hex int rejected");
        expect_err("a = 0o8\n", "line 1", "invalid octal digit rejected");
        expect_err("a = 0b2\n", "line 1", "invalid binary digit rejected");
        expect_err("a = 99999999999999999999999999\n", "line 1", "int64 overflow rejected");
        expect_err("a = 0x8000_0000_0000_0000\n", "line 1", "hex int64 overflow rejected");
        expect_err("a = .5\n", "line 1", "float missing integer part rejected");
        expect_err("a = 5.\n", "line 1", "float missing fractional digits rejected");
        expect_err("a = 01.5\n", "line 1", "float leading zero rejected");
        expect_err("a = 1_.5\n", "line 1", "underscore before decimal point rejected");
        expect_err("a = 1e\n", "line 1", "float missing exponent digits rejected");
        expect_err("a = NaN\n", "line 1", "uppercase NaN rejected");
        expect_err("a = INF\n", "line 1", "uppercase INF rejected");
        expect_err("a = { b = 1 }\na.c = 2\n", "line 2", "cannot extend inline table");
        expect_err("a.b = 1\n[a]\nc = 2\n", "line 2", "cannot reopen dotted table");
        expect_err("[bin]\nname = \"a\"\n[[bin]]\nname = \"b\"\n", "line 3",
                   "[[bin]] conflicts with [bin]");
        expect_err("[[bin]\n", "line 1", "unclosed [[bin] rejected");
        expect_err("a = \"\"\"unclosed\n", "line 1", "unclosed multiline basic string rejected");
        expect_err("a = '''unclosed\n", "line 1", "unclosed multiline literal string rejected");
        expect_err("a = \"\"\"\"\"\"\"\"\"\n", "line 1", "too many consecutive quotes rejected");

        // Deeply nested array > 128 levels must fail gracefully (no stack overflow)
        std::string deep = "a = ";
        deep.append(140, '[');
        deep.append(140, ']');
        deep.push_back('\n');
        expect_err(deep, "line 1", "excessive array nesting depth rejected");
    }

    // 12. Comment-preserving Editor (Algo §3.2)
    {
        // 12a. Untouched render is byte-identical (LF & CRLF)
        constexpr std::string_view kManifest = "# Top-level license header\n"
                                               "[package]\n"
                                               "name = \"my-app\"  # app name\n"
                                               "version = \"0.1.0\"\n"
                                               "description = \"\"\"\n"
                                               "[dependencies]\n"
                                               "fake = \"not a real dep\"\n"
                                               "\"\"\"\n"
                                               "raw_note = '''\n"
                                               "[dev-dependencies]\n"
                                               "fake2 = \"still inside literal\"\n"
                                               "'''\n"
                                               "\n"
                                               "[build]\n"
                                               "flags = [\n"
                                               "    \"-Wall\", # keep warnings\n"
                                               "    \"[dependencies]\",\n"
                                               "    \"-Wextra\",\n"
                                               "]\n"
                                               "\n"
                                               "[dependencies]\n"
                                               "# Local math helper\n"
                                               "math = { path = \"../math\" } # pinned local\n"
                                               "\n"
                                               "# Profile overrides below\n"
                                               "[profile.release]\n"
                                               "opt_level = 3\n"
                                               "\n"
                                               "[[bin]]\n"
                                               "name = \"tool\"\n"
                                               "path = \"src/tool.cpp\"\n";

        auto ed = argo::toml::Editor::parse(kManifest);
        ctx.expect(ed.has_value(), "Editor::parse succeeds on complex manifest");
        if (ed) {
            ctx.expect_eq(ed->render(), std::string(kManifest),
                          "untouched Editor::render is byte-identical");

            // Case A: Update existing key preserving trailing inline comment & comments elsewhere
            ed->set_entry("package", "name", "\"renamed-app\"");
            ed->set_entry("dependencies", "math", "{ path = \"../math-v2\" }");

            // Case B: Insert new key into [dependencies] BEFORE blank line + next-section comment
            ed->set_entry("dependencies", "json", "\"^1.2\"");

            // Verify [[bin]] closed [profile.release] so setting `name` in [profile.release]
            // does NOT touch [[bin]]'s `name = "tool"`.
            ed->set_entry("profile.release", "debug", "true");

            // Case C: Append brand-new [dev-dependencies] section (ignoring the fake one inside
            // raw_note = '''...''')
            ed->set_entry("dev-dependencies", "test-util", "{ path = \"../test-util\" }");

            const auto rendered = ed->render();
            ctx.expect(rendered.contains("name = \"renamed-app\"  # app name"),
                       "set_entry preserves trailing # comment on package.name");
            ctx.expect(
                rendered.contains("math = { path = \"../math-v2\" } # pinned local\n"
                                  "json = \"^1.2\"\n"
                                  "\n"
                                  "# Profile overrides below\n"
                                  "[profile.release]"),
                "new dependency inserted before trailing blank line and next-section comment");
            ctx.expect(rendered.contains("[[bin]]\nname = \"tool\"\n"),
                       "[[bin]] section left untouched");
            ctx.expect(
                rendered.contains("[dev-dependencies]\ntest-util = { path = \"../test-util\" }"),
                "new [dev-dependencies] appended cleanly despite fake header in literal string");

            // Round-trip validation via argo::toml::parse
            const auto doc = ed->validate();
            ctx.expect(doc.has_value(), "edited manifest validates cleanly");
            if (doc) {
                ctx.expect(doc->get_string("package", "name") == "renamed-app",
                           "validated package.name");
                ctx.expect(doc->get_string("dependencies", "json") == "^1.2",
                           "validated new dependency");
                ctx.expect(doc->get_bool("profile.release", "debug") == true,
                           "validated profile.release.debug");
                const auto* dev_dep = doc->get_inline_table("dev-dependencies", "test-util");
                ctx.expect(dev_dep != nullptr && dev_dep->at("path").as_string() == "../test-util",
                           "validated dev-dependencies.test-util");
                const auto* bins = doc->get_table_array("bin");
                ctx.expect(bins != nullptr && bins->size() == 1 &&
                               (*bins)[0].at("name").as_string() == "tool",
                           "validated [[bin]] preserved");
            }

            // Remove multiline array and multiline string entries cleanly
            ctx.expect(ed->remove_entry("build", "flags"),
                       "remove_entry removes multiline array entry");
            ctx.expect(!ed->remove_entry("build", "flags"),
                       "second remove_entry on missing key returns false");
            ctx.expect(ed->remove_entry("package", "description"),
                       "remove_entry removes multiline basic string");
            ctx.expect(ed->remove_entry("dependencies", "math"),
                       "remove_entry removes single-line dependency");

            const auto after_rm = ed->render();
            ctx.expect(after_rm.contains("# Top-level license header"),
                       "top-level comment preserved after removals");
            ctx.expect(after_rm.contains("# Local math helper"),
                       "comment above removed key preserved");
            ctx.expect(!after_rm.contains("-Wextra"), "all lines of multiline array removed");
            ctx.expect(!after_rm.contains("fake = \"not a real dep\""),
                       "all lines of multiline string removed");

            const auto doc2 = ed->validate();
            ctx.expect(doc2.has_value(), "manifest validates after removals");
            if (doc2) {
                ctx.expect(doc2->get_array("build", "flags") == nullptr, "build.flags removed");
                ctx.expect(!doc2->get_string("package", "description").has_value(),
                           "package.description removed");
                ctx.expect(doc2->get_inline_table("dependencies", "math") == nullptr,
                           "dependencies.math removed");
                ctx.expect(doc2->get_string("dependencies", "json") == "^1.2",
                           "sibling dependency json preserved");
            }
        }

        // 12b. CRLF preservation in Editor
        constexpr std::string_view kCrlf = "[package]\r\nname = \"win\"\r\n";
        auto ed_crlf = argo::toml::Editor::parse(kCrlf);
        ctx.expect(ed_crlf.has_value(), "Editor handles CRLF");
        if (ed_crlf) {
            ed_crlf->set_entry("package", "version", "\"0.2.0\"");
            ctx.expect_eq(ed_crlf->render(),
                          std::string("[package]\r\nname = \"win\"\r\nversion = \"0.2.0\"\r\n"),
                          "Editor preserves CRLF line endings");
            ctx.expect(ed_crlf->validate().has_value(), "CRLF edit validates");
        }

        // 12c. Editor::parse rejects malformed TOML
        ctx.expect(!argo::toml::Editor::parse("[unclosed\n").has_value(),
                   "Editor::parse rejects malformed TOML");

        // 12d. Root insertion before [package], empty section insertion, and multiline replacement
        {
            auto ed_root = argo::toml::Editor::parse("[package]\nname = \"a\"\n");
            ctx.expect(ed_root.has_value(), "Editor parses section-first file");
            if (ed_root) {
                ed_root->set_entry("", "version", "1");
                const auto doc = ed_root->validate();
                ctx.expect(doc.has_value() && doc->get_int("", "version") == 1 &&
                               doc->get_string("package", "name") == "a",
                           "root key inserted before [package] stays in root");
            }

            auto ed_empty_sec = argo::toml::Editor::parse(
                "[dependencies]\n\n[build]\nflags = [\n    \"-Wall\",\n] # keep flags comment\n");
            ctx.expect(ed_empty_sec.has_value(), "Editor parses empty section + multiline array");
            if (ed_empty_sec) {
                ed_empty_sec->set_entry("dependencies", "foo", "\"^1.0\"");
                ed_empty_sec->set_entry("build", "flags", "[\"-O2\"]");
                const auto rendered = ed_empty_sec->render();
                ctx.expect(rendered.contains("[dependencies]\nfoo = \"^1.0\"\n\n[build]"),
                           "empty section inserts right under header");
                ctx.expect(rendered.contains("flags = [\"-O2\"] # keep flags comment"),
                           "replacing multiline array preserves closing-line trailing comment");
                const auto doc = ed_empty_sec->validate();
                ctx.expect(doc.has_value() && doc->get_string("dependencies", "foo") == "^1.0",
                           "empty section edit validates");
            }

            auto ed_no_nl = argo::toml::Editor::parse("a = 1");
            ctx.expect(ed_no_nl.has_value() && ed_no_nl->render() == "a = 1",
                       "file without trailing newline round-trips byte-identically");
        }
    }

    // 13. Security / DoS guards: bounded dotted key-path nesting depth
    {
        std::string deep_header = "[";
        for (int i = 0; i < 300; ++i) {
            if (i > 0) {
                deep_header.push_back('.');
            }
            deep_header.push_back('a');
        }
        deep_header += "]\nx = 1\n";
        ctx.expect(!argo::toml::parse(deep_header).has_value(),
                   "rejects excessively deep dotted table header (> 128 segments)");

        std::string deep_kv;
        for (int i = 0; i < 300; ++i) {
            if (i > 0) {
                deep_kv.push_back('.');
            }
            deep_kv.push_back('k');
        }
        deep_kv += " = 1\n";
        ctx.expect(!argo::toml::parse(deep_kv).has_value(),
                   "rejects excessively deep dotted key assignment (> 128 segments)");
    }

    // 14. Quoted dotted table headers (`[target.'cfg(...)'.*]`) in Parser & Editor
    {
        constexpr std::string_view kTargetToml =
            "# Cross-platform manifest\n"
            "[package]\n"
            "name = \"xplat\"\n"
            "version = \"0.1.0\"\n"
            "\n"
            "[profile.dev]\n"
            "opt_level = 0\n"
            "\n"
            "[target.'cfg(windows)'.build]\n"
            "flags = [\"/utf-8\"] # win flags\n"
            "links = [\"ws2_32\"]\n"
            "\n"
            "[target.'cfg(all(unix, clang))'.profile.dev]\n"
            "flags = [\"-fsanitize=address\"]\n"
            "\n"
            "[target.\"cfg(msvc)\".dependencies]\n"
            "win-sdk = { path = \"../win-sdk\" }\n"
            "\n"
            "[target.'cfg(target_os = \"windows\")'.build]\n"
            "defines = [\"WIN32_LEAN_AND_MEAN\"]\n"
            "\n"
            "[a.\"b.c\".d]\n"
            "val = 99\n";

        const auto doc = argo::toml::parse(kTargetToml);
        ctx.expect(doc.has_value(), "quoted dotted [target.'cfg(...)'.*] headers parse cleanly");
        if (doc) {
            // Existing flat get_table("profile.dev") remains intact
            ctx.expect(doc->get_int("profile.dev", "opt_level") == 0,
                       "profile.dev flat lookup works alongside quoted target tables");

            // Document::root preserves exact key segments: target -> cfg(windows) -> build
            const auto target_it = doc->root.find("target");
            ctx.expect(target_it != doc->root.end() && target_it->second.as_table() != nullptr,
                       "root['target'] exists as table");
            if (target_it != doc->root.end() && target_it->second.as_table() != nullptr) {
                const auto& target_tbl = *target_it->second.as_table();
                ctx.expect(target_tbl.contains("cfg(windows)"),
                           "root.target preserves exact 'cfg(windows)' segment");
                ctx.expect(target_tbl.contains("cfg(all(unix, clang))"),
                           "root.target preserves exact 'cfg(all(unix, clang))' segment");
                ctx.expect(target_tbl.contains("cfg(msvc)"),
                           "root.target preserves exact 'cfg(msvc)' segment");
                ctx.expect(target_tbl.contains("cfg(target_os = \"windows\")"),
                           "root.target preserves quoted inner string in cfg key");

                const auto* win_tbl = target_tbl.at("cfg(windows)").as_table();
                ctx.expect(win_tbl != nullptr && win_tbl->contains("build"),
                           "root.target['cfg(windows)'].build exists");
                if (win_tbl && win_tbl->contains("build")) {
                    const auto* b_tbl = win_tbl->at("build").as_table();
                    ctx.expect(b_tbl != nullptr && b_tbl->at("links").as_string_array() != nullptr,
                               "build.links accessible through root hierarchy");
                }
            }

            // Document::root preserves literal dot inside quoted segment `[a."b.c".d]`
            const auto* a_tbl = doc->root.at("a").as_table();
            ctx.expect(a_tbl != nullptr && a_tbl->contains("b.c"),
                       "root.a preserves literal dot inside 'b.c' segment");

            // Both flat and TOML-quoted get_table lookups work seamlessly
            ctx.expect(doc->get_table("target.cfg(windows).build") != nullptr,
                       "flat get_table(\"target.cfg(windows).build\") works");
            ctx.expect(doc->get_table("target.'cfg(windows)'.build") != nullptr,
                       "quoted get_table(\"target.'cfg(windows)'.build\") works");
            ctx.expect(doc->get_table("target.'cfg(all(unix, clang))'.profile.dev") != nullptr,
                       "quoted get_table for nested profile.dev works");
            ctx.expect(doc->get_table("target.\"cfg(msvc)\".dependencies") != nullptr,
                       "double-quoted get_table for dependencies works");
            ctx.expect(doc->get_int("a.\"b.c\".d", "val") == 99,
                       "quoted segment containing dot resolves cleanly via get_int");
            ctx.expect(doc->get_string_array("target.'cfg(target_os = \"windows\")'.build",
                                             "defines") != nullptr,
                       "cfg header with inner double quotes resolves via get_string_array");
        }

        // Comment-preserving Editor safety on `[target.'cfg(...)'.*]` sections
        auto ed = argo::toml::Editor::parse(kTargetToml);
        ctx.expect(ed.has_value(), "Editor::parse succeeds on quoted dotted target headers");
        if (ed) {
            ctx.expect_eq(ed->render(), std::string(kTargetToml),
                          "Editor round-trips quoted dotted headers byte-identically");

            // Update existing key inside [target.'cfg(windows)'.build] preserving comment & header
            ed->set_entry("target.'cfg(windows)'.build", "flags", "[\"/utf-8\", \"/W4\"]");
            // Insert new key using flat unquoted lookup against existing quoted section
            ed->set_entry("target.cfg(windows).build", "defines", "[\"UNICODE\"]");
            // Append brand-new quoted section via quoted syntax
            ed->set_entry("target.'cfg(macos)'.build", "links", "[\"c++\"]");
            // Append brand-new section via unquoted flat syntax -> must emit valid quoted header!
            ed->set_entry("target.cfg(linux).build", "links", "[\"pthread\"]");
            // Remove a key inside double-quoted header section
            ctx.expect(ed->remove_entry("target.\"cfg(msvc)\".dependencies", "win-sdk"),
                       "remove_entry works inside [target.\"cfg(msvc)\".dependencies]");
            ctx.expect(!ed->remove_entry("target.\"cfg(msvc)\".dependencies", "win-sdk"),
                       "second remove_entry returns false");

            const auto rendered = ed->render();
            ctx.expect(rendered.contains("[target.'cfg(windows)'.build]\n"
                                         "flags = [\"/utf-8\", \"/W4\"] # win flags\n"
                                         "links = [\"ws2_32\"]\n"
                                         "defines = [\"UNICODE\"]\n"),
                       "Editor updates & inserts in [target.'cfg(windows)'.build] cleanly");
            ctx.expect(rendered.contains("[target.'cfg(all(unix, clang))'.profile.dev]\n"
                                         "flags = [\"-fsanitize=address\"]\n"),
                       "sibling [target.'cfg(all(unix, clang))'.profile.dev] untouched");
            ctx.expect(rendered.contains("[target.'cfg(macos)'.build]\nlinks = [\"c++\"]"),
                       "Editor appends quoted [target.'cfg(macos)'.build] cleanly");
            ctx.expect(rendered.contains("[target.'cfg(linux)'.build]\nlinks = [\"pthread\"]"),
                       "Editor auto-quotes unquoted flat section name on append");

            const auto validated = ed->validate();
            ctx.expect(validated.has_value(),
                       "edited manifest with [target.'cfg(...)'.*] validates cleanly");
            if (validated) {
                const auto* win_defs =
                    validated->get_string_array("target.'cfg(windows)'.build", "defines");
                ctx.expect(win_defs != nullptr && win_defs->size() == 1 &&
                               (*win_defs)[0] == "UNICODE",
                           "validated inserted defines in target.'cfg(windows)'.build");
                const auto* lin_links =
                    validated->get_string_array("target.'cfg(linux)'.build", "links");
                ctx.expect(lin_links != nullptr && lin_links->size() == 1 &&
                               (*lin_links)[0] == "pthread",
                           "validated auto-quoted target.'cfg(linux)'.build");
                ctx.expect(validated->get_inline_table("target.\"cfg(msvc)\".dependencies",
                                                       "win-sdk") == nullptr,
                           "validated removed win-sdk dependency");
            }
        }
    }

    // 15. UTF-8 BOM stripping in parse(), Editor::parse(), and Manifest roundtrip
    {
        const std::string bom_manifest =
            "\xEF\xBB\xBF[package]\r\n"
            "name = \"win-bom\"\r\n"
            "version = \"0.1.0\"\r\n"
            "edition = \"23\"\r\n"
            "\r\n"
            "[dependencies]\r\n"
            "foo = { path = \"../foo\" }\r\n";

        // 15a. argo::toml::parse strips leading UTF-8 BOM
        const auto doc = argo::toml::parse(bom_manifest);
        ctx.expect(doc.has_value(), "argo::toml::parse handles leading UTF-8 BOM");
        if (doc) {
            ctx.expect(doc->get_string("package", "name") == "win-bom",
                       "BOM parse preserves package.name");
            ctx.expect(doc->get_string("package", "version") == "0.1.0",
                       "BOM parse preserves package.version");
        }

        // 15b. BOM-only input parses as empty document
        const auto bom_only = argo::toml::parse("\xEF\xBB\xBF");
        ctx.expect(bom_only.has_value() && bom_only->root.empty(),
                   "BOM-only TOML parses as empty document");

        // 15c. Line numbers on errors remain accurate after BOM stripping
        const auto bom_err1 = argo::toml::parse("\xEF\xBB\xBF[unclosed\nname = \"a\"\n");
        ctx.expect(!bom_err1.has_value() && bom_err1.error().contains("line 1"),
                   "BOM-prefixed line 1 error still reports line 1");
        const auto bom_err2 = argo::toml::parse("\xEF\xBB\xBF[package]\nbad_line\n");
        ctx.expect(!bom_err2.has_value() && bom_err2.error().contains("line 2"),
                   "BOM-prefixed line 2 error still reports line 2");

        // 15d. Manifest parse works directly on BOM-prefixed Argo.toml
        const auto manifest = argo::manifest::parse_manifest(bom_manifest);
        ctx.expect(manifest.has_value(), "argo::manifest::parse_manifest accepts UTF-8 BOM");
        if (manifest) {
            ctx.expect_eq(manifest->package.name, std::string("win-bom"),
                          "BOM Manifest package.name");
            ctx.expect_eq(manifest->package.version, std::string("0.1.0"),
                          "BOM Manifest package.version");
            ctx.expect_eq(manifest->dependencies.size(), std::size_t{1},
                          "BOM Manifest dependencies count");
        }

        // 15e. Editor::parse handles leading UTF-8 BOM without duplicating [package] or corrupting
        // render(), and edited output round-trips through parse_manifest cleanly
        auto ed = argo::toml::Editor::parse(bom_manifest);
        ctx.expect(ed.has_value(), "Editor::parse succeeds on BOM-prefixed manifest");
        if (ed) {
            ed->set_entry("package", "version", "\"0.2.0\"");
            ed->set_entry("dependencies", "bar", "{ path = \"../bar\" }");
            const auto rendered = ed->render();
            ctx.expect(!rendered.starts_with("\xEF\xBB\xBF"),
                       "Editor::render strips UTF-8 BOM cleanly");
            ctx.expect(rendered.starts_with("[package]\r\n"),
                       "Editor::render starts cleanly at [package] preserving CRLF");
            ctx.expect_eq(rendered.find("[package]", 1), std::string::npos,
                          "Editor did not duplicate [package] header after BOM");

            const auto validated = ed->validate();
            ctx.expect(validated.has_value(), "edited BOM manifest validates cleanly");

            const auto manifest_rt = argo::manifest::parse_manifest(rendered);
            ctx.expect(manifest_rt.has_value(),
                       "edited BOM manifest round-trips through parse_manifest");
            if (manifest_rt) {
                ctx.expect_eq(manifest_rt->package.name, std::string("win-bom"),
                              "round-trip Manifest package.name");
                ctx.expect_eq(manifest_rt->package.version, std::string("0.2.0"),
                              "round-trip Manifest updated version");
                ctx.expect_eq(manifest_rt->dependencies.size(), std::size_t{2},
                              "round-trip Manifest dependencies count == 2");
            }
        }
    }

    return ctx.summary();
}
