import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.process;
import argo.process.native;
import argo.build.bloat;

namespace {

class MockBloatRunner final : public argo::process::ProcessRunner {
  public:
    std::set<std::string, std::less<>> available_tools;
    std::string size_stdout;
    std::string nm_stdout;
    int nm_exit_code = 0;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        if (spec.args.size() == 2 && spec.args[1] == "--version") {
            if (available_tools.contains(spec.args[0])) {
                return argo::process::ProcessResult{0, "LLVM version 21.0.0\n"};
            }
            return std::unexpected(std::format("not found: {}", spec.args[0]));
        }
        if (spec.args.size() >= 2 && spec.args[1] == "-A") {
            return argo::process::ProcessResult{0, size_stdout, size_stdout, ""};
        }
        if (!spec.args.empty() &&
            (spec.args[0].find("nm") != std::string::npos)) {
            return argo::process::ProcessResult{nm_exit_code, nm_stdout, nm_stdout, ""};
        }
        return std::unexpected("unexpected mock command");
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. parse_byte_size & format_byte_size_short
    {
        auto b0 = argo::build::parse_byte_size("0");
        ctx.expect(b0.has_value() && *b0 == 0ULL, "0 parses to 0");

        auto b512 = argo::build::parse_byte_size("512B");
        ctx.expect(b512.has_value() && *b512 == 512ULL, "512B parses to 512");

        auto k4 = argo::build::parse_byte_size("4K");
        ctx.expect(k4.has_value() && *k4 == 4096ULL, "4K parses to 4096");

        auto kib64 = argo::build::parse_byte_size("64kib");
        ctx.expect(kib64.has_value() && *kib64 == 64ULL * 1024ULL, "64kib parses to 65536");

        auto m2 = argo::build::parse_byte_size("2MiB");
        ctx.expect(m2.has_value() && *m2 == 2ULL * 1024ULL * 1024ULL, "2MiB parses to 2097152");

        auto g1 = argo::build::parse_byte_size("1g");
        ctx.expect(g1.has_value() && *g1 == 1024ULL * 1024ULL * 1024ULL, "1g parses to 1 GiB");

        ctx.expect(!argo::build::parse_byte_size("").has_value(), "empty rejected");
        ctx.expect(!argo::build::parse_byte_size("-4K").has_value(), "negative rejected");
        ctx.expect(!argo::build::parse_byte_size("10XB").has_value(), "unknown suffix rejected");
        ctx.expect(!argo::build::parse_byte_size("abc").has_value(), "non-numeric rejected");
        ctx.expect(!argo::build::parse_byte_size("99999999999999999999G").has_value(),
                   "overflow rejected");

        ctx.expect_eq(argo::build::format_byte_size_short(512), std::string("512 B"),
                      "format 512 B");
        ctx.expect_eq(argo::build::format_byte_size_short(328ULL * 1024ULL),
                      std::string("328.0 KiB"), "format 328.0 KiB");
        ctx.expect_eq(argo::build::format_byte_size_short(4403ULL), std::string("4.3 KiB"),
                      "format 4.3 KiB");
        ctx.expect_eq(argo::build::format_byte_size_short(2ULL * 1024ULL * 1024ULL),
                      std::string("2.0 MiB"), "format 2.0 MiB");
    }

    // 2. extract_symbol_namespace
    {
        ctx.expect_eq(argo::build::extract_symbol_namespace("main"), std::string("(global)"),
                      "plain global symbol");
        ctx.expect_eq(argo::build::extract_symbol_namespace(
                          "read_msghdr(void*, __sanitizer::__sanitizer_msghdr*, long)"),
                      std::string("(global)"), "global function with namespaced params");
        ctx.expect_eq(argo::build::extract_symbol_namespace("mylib::Engine::run(int)"),
                      std::string("mylib::Engine"), "namespace + class prefix");
        ctx.expect_eq(argo::build::extract_symbol_namespace(
                          "int mylib::Engine<double>::compute(std::vector<int> const&) const"),
                      std::string("mylib::Engine"), "strips return type and template args");
        ctx.expect_eq(
            argo::build::extract_symbol_namespace(
                "std::__1::basic_format_context<std::__1::back_insert_iterator<char>, "
                "char>::iterator std::__1::__formatter::__format_floating_point[abi:ne210108]"
                "<double, char>(double)"),
            std::string("std"), "collapses libc++ std::__1 with complex return type to std");
        ctx.expect_eq(
            argo::build::extract_symbol_namespace(
                "argo::test::TempDir@argo.test::create(std::__1::basic_string_view<char>)"),
            std::string("argo::test"), "strips C++23 module suffix");
        ctx.expect_eq(argo::build::extract_symbol_namespace("mylib::helper(int)"),
                      std::string("mylib"), "single namespace prefix");
        ctx.expect_eq(argo::build::extract_symbol_namespace("(anonymous namespace)::worker()"),
                      std::string("(anonymous namespace)"), "anonymous namespace preserved");
    }

    // 3. parse_size_sysv_output (ELF + Mach-O section names)
    {
        const std::string elf_size =
            "/path/to/app  :\n"
            "section                  size       addr\n"
            ".init                      27     999424\n"
            ".text                  102400     999680\n"
            ".rodata                 32768    1102080\n"
            ".data.rel.ro            16384    1134848\n"
            ".data                    4096    1151232\n"
            ".bss                     2048    1155328\n"
            "Total                  157723\n";
        const auto secs = argo::build::parse_size_sysv_output(elf_size);
        ctx.expect_eq(secs.text, std::uint64_t{102400}, "ELF .text parsed");
        ctx.expect_eq(secs.rodata, std::uint64_t{32768}, "ELF .rodata parsed");
        ctx.expect_eq(secs.data, std::uint64_t{4096}, "ELF .data parsed (excluding .data.rel.ro)");
        ctx.expect_eq(secs.bss, std::uint64_t{2048}, "ELF .bss parsed");

        const std::string macho_size =
            "app:\n"
            "section          size     addr\n"
            "__text          20000     4096\n"
            "__const          8000    24096\n"
            "__data           1000    32096\n"
            "__bss             500    33096\n";
        const auto m_secs = argo::build::parse_size_sysv_output(macho_size);
        ctx.expect_eq(m_secs.text, std::uint64_t{20000}, "Mach-O __text parsed");
        ctx.expect_eq(m_secs.rodata, std::uint64_t{8000}, "Mach-O __const parsed");
        ctx.expect_eq(m_secs.data, std::uint64_t{1000}, "Mach-O __data parsed");
        ctx.expect_eq(m_secs.bss, std::uint64_t{500}, "Mach-O __bss parsed");

        const std::string pe_size =
            "app.exe  :\n"
            "section          size        addr\n"
            ".text           65536  5368713216\n"
            ".rdata          24576  5368778752\n"
            ".data            8192  5368803328\n"
            ".pdata           4096  5368811520\n"
            ".bss             1024  5368815616\n"
            "Total          103424\n";
        const auto pe_secs = argo::build::parse_size_sysv_output(pe_size);
        ctx.expect_eq(pe_secs.text, std::uint64_t{65536}, "PE/COFF .text parsed");
        ctx.expect_eq(pe_secs.rodata, std::uint64_t{24576}, "PE/COFF .rdata folded into rodata");
        ctx.expect_eq(pe_secs.data, std::uint64_t{8192}, "PE/COFF .data parsed");
        ctx.expect_eq(pe_secs.bss, std::uint64_t{1024}, "PE/COFF .bss parsed");
    }

    // 4. parse_nm_text_symbols filters code symbols, ignores zero-size and data symbols, sorts desc
    {
        const std::string nm_out =
            "0000000000001000 0000000000000512 T main\n"
            "0000000000002000 0000000000004096 t mylib::Engine::run(int)\n"
            "0000000000006000 0000000000008192 W std::__1::vector<int>::push_back(int const&)\n"
            "0000000000014000 0000000000000000 T zero_sized_fn\n"
            "0000000000015000 0000000000065536 b global_bss_buffer\n"
            "0000000000080000 0000000000016384 D global_data_table\n"
            "                 U printf\n"
            "0000000000096000 0000000000002048 w mylib::Engine::helper()\n";

        const auto syms = argo::build::parse_nm_text_symbols(nm_out);
        ctx.expect_eq(syms.size(), std::size_t{4}, "kept 4 non-zero T/t/W/w text symbols");
        if (syms.size() == 4) {
            ctx.expect_eq(syms[0].size, std::uint64_t{8192}, "largest symbol first (8192)");
            ctx.expect_eq(syms[0].group, std::string("std"), "syms[0].group == std");
            ctx.expect_eq(syms[1].size, std::uint64_t{4096}, "second largest (4096)");
            ctx.expect_eq(syms[1].group, std::string("mylib::Engine"),
                          "syms[1].group == mylib::Engine");
            ctx.expect_eq(syms[2].size, std::uint64_t{2048}, "third largest (2048)");
            ctx.expect_eq(syms[3].size, std::uint64_t{512}, "smallest last (512)");
            ctx.expect_eq(syms[3].group, std::string("(global)"), "syms[3].group == (global)");
        }
    }

    // 5. analyze_binary_bloat (mocked runner): warn/max counts across ALL symbols before top_n,
    //    namespace aggregation, snapshot delta, and text + JSON output
    {
        auto tmp = argo::test::TempDir::create("bloat-mock");
        ctx.expect(tmp.has_value(), "created temp dir for bloat snapshot");
        if (tmp) {
            const auto snapshot = tmp->path() / "bloat-snapshot.json";

            MockBloatRunner runner;
            runner.available_tools = {"llvm-size-21", "llvm-nm-21"};
            runner.size_stdout =
                "app :\n"
                "section   size  addr\n"
                ".text    20000  4096\n"
                ".rodata   5000 24096\n"
                ".data     1000 29096\n"
                ".bss       500 30096\n";
            runner.nm_stdout =
                "00001000 00009000 T mylib::Engine::hot_kernel(int)\n"
                "0000a000 00005000 t mylib::Engine::cold_path(int)\n"
                "0000f000 00004000 W std::__1::sort(int*, int*)\n"
                "00013000 00002000 T main\n";

            // First run: symbol mode with top_n=2, warn=3000 (3 symbols exceed), max=6000 (1 exceeds)
            argo::build::BloatOptions opts;
            opts.top_n = 2;
            opts.group_by = "symbol";
            opts.warn_symbol_size = 3000;
            opts.max_symbol_size = 6000;

            const auto rep1 = argo::build::analyze_binary_bloat("/virtual/app", opts, runner, snapshot);
            ctx.expect(rep1.has_value(), "first analyze_binary_bloat succeeds");
            if (rep1) {
                ctx.expect(!rep1->previous_sections.has_value(),
                           "first run has no previous_sections");
                ctx.expect_eq(rep1->total_text_symbols, std::size_t{4}, "4 total text symbols");
                ctx.expect_eq(rep1->top_symbols.size(), std::size_t{2}, "sliced to top_n=2");
                ctx.expect_eq(rep1->warn_exceeded_count, std::size_t{3},
                              "warn_exceeded_count counts all 3 symbols > 3000 before top_n slice");
                ctx.expect_eq(rep1->max_exceeded_count, std::size_t{1},
                              "max_exceeded_count counts 1 symbol > 6000");
                if (!rep1->top_symbols.empty()) {
                    ctx.expect(std::abs(rep1->top_symbols[0].pct_text - 45.0) < 1e-6,
                               "top symbol is 45.0% of .text");
                }
            }

            // Second run: updated .text size -> snapshot delta populated + namespace grouping
            runner.size_stdout =
                "app :\n"
                "section   size  addr\n"
                ".text    22048  4096\n"
                ".rodata   4488 26144\n"
                ".data     1000 30632\n"
                ".bss       500 31632\n";

            argo::build::BloatOptions ns_opts;
            ns_opts.top_n = 10;
            ns_opts.group_by = "namespace";
            ns_opts.warn_symbol_size = 3000;
            ns_opts.max_symbol_size = 6000;

            const auto rep2 =
                argo::build::analyze_binary_bloat("/virtual/app", ns_opts, runner, snapshot);
            ctx.expect(rep2.has_value(), "second analyze_binary_bloat succeeds");
            if (rep2) {
                ctx.expect(rep2->previous_sections.has_value(),
                           "second run loads previous_sections from snapshot");
                if (rep2->previous_sections) {
                    ctx.expect_eq(rep2->previous_sections->text, std::uint64_t{20000},
                                  "previous .text == 20000");
                }
                ctx.expect_eq(rep2->top_symbols.size(), std::size_t{3},
                              "3 aggregated namespaces: mylib::Engine, std, (global)");
                if (rep2->top_symbols.size() == 3) {
                    ctx.expect_eq(rep2->top_symbols[0].name, std::string("mylib::Engine"),
                                  "mylib::Engine ranks first");
                    ctx.expect_eq(rep2->top_symbols[0].size, std::uint64_t{14000},
                                  "mylib::Engine aggregated size == 9000 + 5000");
                    ctx.expect_eq(rep2->top_symbols[1].name, std::string("std"), "std ranks second");
                    ctx.expect_eq(rep2->top_symbols[1].size, std::uint64_t{4000},
                                  "std size == 4000");
                    ctx.expect_eq(rep2->top_symbols[2].name, std::string("(global)"),
                                  "(global) ranks third");
                }

                // Verify text & JSON formatters
                const std::string text = argo::build::format_bloat_text(*rep2, ns_opts);
                ctx.expect(text.find("mylib::Engine") != std::string::npos,
                           "text report includes namespace");
                ctx.expect(text.find("+2.0 KiB") != std::string::npos,
                           "text report shows +2.0 KiB .text delta");
                ctx.expect(text.find("-512 B") != std::string::npos,
                           "text report shows -512 B .rodata delta");
                ctx.expect(text.find("--warn-symbol-size") != std::string::npos,
                           "text report mentions warn threshold");
                ctx.expect(text.find("--max-symbol-size") != std::string::npos,
                           "text report mentions max threshold");

                const std::string json_str = argo::build::format_bloat_json(*rep2, ns_opts);
                const auto parsed = argo::json::parse_json(json_str);
                ctx.expect(parsed.has_value(), "bloat JSON parses cleanly");
                if (parsed) {
                    const auto* deltas = parsed->find("section_deltas");
                    ctx.expect(deltas != nullptr && deltas->is_object(), "JSON has section_deltas");
                    if (deltas != nullptr && deltas->is_object()) {
                        const auto* dt = deltas->find("text");
                        const auto* dr = deltas->find("rodata");
                        ctx.expect(dt != nullptr && dt->as_int() != nullptr && *dt->as_int() == 2048,
                                   "JSON section_deltas.text == +2048");
                        ctx.expect(dr != nullptr && dr->as_int() != nullptr && *dr->as_int() == -512,
                                   "JSON section_deltas.rodata == -512");
                    }
                    const auto* we = parsed->find("warn_exceeded_count");
                    const auto* me = parsed->find("max_exceeded_count");
                    ctx.expect(we != nullptr && we->as_int() != nullptr && *we->as_int() == 3,
                               "JSON warn_exceeded_count == 3");
                    ctx.expect(me != nullptr && me->as_int() != nullptr && *me->as_int() == 1,
                               "JSON max_exceeded_count == 1");
                }
            }
        }
    }

    // 6. Windows PE/COFF graceful degradation when nm produces no symbol sizes or fails
    {
        const std::string pe_size =
            "demo.exe :\n"
            "section   size  addr\n"
            ".text    40960  4096\n"
            ".rdata   12288 45056\n"
            ".data     2048 57344\n"
            ".bss       512 59392\n";

        // 6a. nm succeeds with empty/sizeless output on PE/COFF binary -> reports sections + note
        {
            MockBloatRunner pe_runner;
#ifdef _WIN32
            pe_runner.available_tools = {"llvm-size.exe", "llvm-nm.exe"};
#else
            pe_runner.available_tools = {"llvm-size", "llvm-nm"};
#endif
            pe_runner.size_stdout = pe_size;
            pe_runner.nm_stdout = "";
            argo::build::BloatOptions opts;
            const auto rep = argo::build::analyze_binary_bloat("demo.exe", opts, pe_runner);
            ctx.expect(rep.has_value(), "PE/COFF bloat succeeds with section sizes when nm empty");
            if (rep) {
                ctx.expect_eq(rep->sections.text, std::uint64_t{40960}, "PE .text reported");
                ctx.expect_eq(rep->sections.rodata, std::uint64_t{12288}, "PE .rdata reported");
                ctx.expect(rep->top_symbols.empty(), "PE has 0 per-symbol sizes");
                ctx.expect(!rep->notes.empty() &&
                               rep->notes[0].find("ELF/DWARF") != std::string::npos,
                           "PE report explains per-symbol sizes require ELF/DWARF");

                const std::string text = argo::build::format_bloat_text(*rep, opts);
                ctx.expect(text.find("ELF/DWARF") != std::string::npos &&
                               text.find("40.0 KiB") != std::string::npos,
                           "PE text output renders sections and ELF/DWARF diagnostic");

                const std::string json_str = argo::build::format_bloat_json(*rep, opts);
                const auto parsed = argo::json::parse_json(json_str);
                ctx.expect(parsed.has_value(), "PE JSON parses cleanly");
                if (parsed) {
                    const auto* notes = parsed->find("notes");
                    ctx.expect(notes != nullptr && notes->is_array() &&
                                   notes->as_array()->size() == 1,
                               "PE JSON includes diagnostic notes array");
                }
            }
            // Verify llvm-nm received `--demangle` (not `-C`).
            bool saw_demangle = false;
            for (const auto& call : pe_runner.recorded) {
                if (call.args.size() >= 2 && call.args[0].find("llvm-nm") != std::string::npos &&
                    call.args[1] == "--demangle") {
                    saw_demangle = true;
                }
            }
            ctx.expect(saw_demangle, "llvm-nm(.exe) uses --demangle flag");
        }

        // 6b. nm exits non-zero on PE/COFF (e.g. `no symbols`) -> still reports section sizes
        {
            MockBloatRunner pe_runner;
            pe_runner.available_tools = {"llvm-size", "llvm-nm"};
            pe_runner.size_stdout = pe_size;
            pe_runner.nm_exit_code = 1;
            pe_runner.nm_stdout = "llvm-nm: demo.exe: no symbols\n";
            argo::build::BloatOptions opts;
            const auto rep = argo::build::analyze_binary_bloat("demo.exe", opts, pe_runner);
            ctx.expect(rep.has_value() && rep->sections.text == 40960 && !rep->notes.empty(),
                       "PE/COFF bloat degrades gracefully when nm exits non-zero");
        }

        // 6c. nm unavailable while size succeeds on PE/COFF -> still reports section sizes
        {
            MockBloatRunner pe_runner;
            pe_runner.available_tools = {"llvm-size"};
            pe_runner.size_stdout = pe_size;
            argo::build::BloatOptions opts;
            const auto rep = argo::build::analyze_binary_bloat("demo.exe", opts, pe_runner);
            ctx.expect(rep.has_value() && rep->sections.rodata == 12288 && !rep->notes.empty(),
                       "PE/COFF bloat degrades gracefully when nm is absent");
        }
    }

    // 7. Live run against `/proc/self/exe` on Linux via NativeProcessRunner
#ifdef __linux__
    {
        std::error_code ec;
        const auto self_exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        ctx.expect(!ec && !self_exe.empty(), "resolved /proc/self/exe symlink");
        if (!ec && !self_exe.empty()) {
            argo::process::NativeProcessRunner posix;
            argo::build::BloatOptions live_opts;
            live_opts.top_n = 10;
            live_opts.group_by = "symbol";

            const auto live = argo::build::analyze_binary_bloat(self_exe, live_opts, posix);
            ctx.expect(live.has_value(), "live analyze_binary_bloat on /proc/self/exe succeeds");
            if (live) {
                ctx.expect(live->sections.text > 0,
                           "live /proc/self/exe has non-zero .text section");
                ctx.expect(live->total_text_symbols > 0,
                           "live /proc/self/exe has parsed text symbols");
                ctx.expect(!live->top_symbols.empty(), "live /proc/self/exe returns top symbols");

                const std::string live_json = argo::build::format_bloat_json(*live, live_opts);
                ctx.expect(argo::json::parse_json(live_json).has_value(),
                           "live bloat report serializes to valid JSON");
            }
        }
    }
#endif

    return ctx.summary();
}
