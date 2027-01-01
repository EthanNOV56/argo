import std;
import argo.test;
import argo.fs;

int main() {
    argo::test::Context ctx;

    auto tmp_res = argo::test::TempDir::create("fs_test");
    ctx.expect(tmp_res.has_value(), "TempDir created for fs_test");
    if (!tmp_res) {
        return ctx.summary();
    }
    const auto& root = tmp_res->path();

    // 1. exists & is_directory on root and missing path
    {
        const auto root_exists = argo::fs::exists(root);
        ctx.expect(root_exists.has_value() && *root_exists, "root exists");

        const auto root_is_dir = argo::fs::is_directory(root);
        ctx.expect(root_is_dir.has_value() && *root_is_dir, "root is a directory");

        const auto missing = root / "does_not_exist";
        const auto missing_exists = argo::fs::exists(missing);
        ctx.expect(missing_exists.has_value() && !*missing_exists, "missing path does not exist");

        const auto missing_is_dir = argo::fs::is_directory(missing);
        ctx.expect(missing_is_dir.has_value() && !*missing_is_dir,
                   "missing path is not a directory");
    }

    // 2. create_directories (nested + idempotent on existing dir)
    {
        const auto nested = root / "a" / "b" / "c";
        const auto created = argo::fs::create_directories(nested);
        ctx.expect(created.has_value(), "create_directories creates nested directories");

        const auto nested_is_dir = argo::fs::is_directory(nested);
        ctx.expect(nested_is_dir.has_value() && *nested_is_dir, "nested path is a directory");

        const auto again = argo::fs::create_directories(nested);
        ctx.expect(again.has_value(), "create_directories succeeds when directory already exists");
    }

    // 3. write_text_file & read_text_file round-trip (multi-line)
    {
        const auto file = root / "hello.txt";
        constexpr std::string_view kContent = "line 1\nline 2\n[package]\nname = \"argo\"\n";

        const auto written = argo::fs::write_text_file(file, kContent);
        ctx.expect(written.has_value(), "write_text_file succeeds");

        const auto file_exists = argo::fs::exists(file);
        ctx.expect(file_exists.has_value() && *file_exists, "written file exists");

        const auto file_is_dir = argo::fs::is_directory(file);
        ctx.expect(file_is_dir.has_value() && !*file_is_dir, "regular file is not a directory");

        const auto read_back = argo::fs::read_text_file(file);
        ctx.expect(read_back.has_value(), "read_text_file succeeds");
        if (read_back) {
            ctx.expect_eq(*read_back, std::string(kContent), "read_text_file matches written data");
        }
    }

    // 4. Empty file round-trip (catches the `ss << in.rdbuf()` failbit footgun!)
    {
        const auto empty_file = root / "empty.txt";
        const auto written = argo::fs::write_text_file(empty_file, "");
        ctx.expect(written.has_value(), "write_text_file accepts empty content");

        const auto read_back = argo::fs::read_text_file(empty_file);
        ctx.expect(read_back.has_value(), "read_text_file succeeds on 0-byte empty file");
        if (read_back) {
            ctx.expect_eq(*read_back, std::string(""), "empty file reads as empty string");
        }
    }

    // 5. Overwriting existing file truncates old content
    {
        const auto file = root / "overwrite.txt";
        ctx.expect(argo::fs::write_text_file(file, "long original content").has_value(),
                   "initial write succeeds");
        ctx.expect(argo::fs::write_text_file(file, "short").has_value(),
                   "overwrite write succeeds");

        const auto read_back = argo::fs::read_text_file(file);
        ctx.expect(read_back.has_value(), "read_text_file after overwrite succeeds");
        if (read_back) {
            ctx.expect_eq(*read_back, std::string("short"), "overwrite truncated old bytes");
        }
    }

    // 6. remove_all (removes directory tree and is idempotent on missing path)
    {
        const auto tree = root / "to_clean";
        ctx.expect(argo::fs::create_directories(tree / "sub").has_value(),
                   "create dir tree for remove_all");
        ctx.expect(argo::fs::write_text_file(tree / "sub" / "a.txt", "hi").has_value(),
                   "create nested file for remove_all");

        ctx.expect(argo::fs::remove_all(tree).has_value(), "remove_all deletes directory tree");
        const auto still_there = argo::fs::exists(tree);
        ctx.expect(still_there.has_value() && !*still_there, "removed tree no longer exists");

        ctx.expect(argo::fs::remove_all(tree).has_value(),
                   "remove_all succeeds on already-missing path");
    }

    // 7. last_write_time & is_up_to_date
    {
        using namespace std::chrono_literals;
        const auto src = root / "input.cpp";
        const auto obj = root / "output.o";
        ctx.expect(argo::fs::write_text_file(src, "int x = 1;").has_value(), "write input.cpp");
        ctx.expect(argo::fs::write_text_file(obj, "fake obj").has_value(), "write output.o");

        const auto src_time = argo::fs::last_write_time(src);
        ctx.expect(src_time.has_value(), "last_write_time returns timestamp for existing file");
        ctx.expect(!argo::fs::last_write_time(root / "no_such_file").has_value(),
                   "last_write_time returns nullopt for missing file");

        if (src_time) {
            std::error_code ec;
            // Make output strictly newer than input
            std::filesystem::last_write_time(obj, *src_time + 5s, ec);
            ctx.expect(!ec, "adjust output.o mtime +5s");
            const std::array<std::filesystem::path, 1> inputs{src};
            ctx.expect(argo::fs::is_up_to_date(obj, inputs),
                       "is_up_to_date is true when output is newer than input");

            // Make input strictly newer than output
            std::filesystem::last_write_time(src, *src_time + 10s, ec);
            ctx.expect(!ec, "adjust input.cpp mtime +10s");
            ctx.expect(!argo::fs::is_up_to_date(obj, inputs),
                       "is_up_to_date is false when input is newer than output");

            // Missing output or missing input -> false
            ctx.expect(!argo::fs::is_up_to_date(root / "missing.o", inputs),
                       "is_up_to_date is false when output is missing");
            const std::array<std::filesystem::path, 1> missing_inputs{root / "missing.cpp"};
            ctx.expect(!argo::fs::is_up_to_date(obj, missing_inputs),
                       "is_up_to_date is false when an input is missing");
        }
    }

    // 8. list_files_recursive (filters extensions and returns sorted paths)
    {
        const auto src_tree = root / "scan_src";
        ctx.expect(argo::fs::create_directories(src_tree / "sub").has_value(), "create scan_src");
        ctx.expect(argo::fs::write_text_file(src_tree / "z.cpp", "").has_value(), "write z.cpp");
        ctx.expect(argo::fs::write_text_file(src_tree / "sub" / "a.cppm", "").has_value(),
                   "write sub/a.cppm");
        ctx.expect(argo::fs::write_text_file(src_tree / "README.md", "").has_value(),
                   "write README.md");

        constexpr std::array<std::string_view, 2> kExts{".cppm", ".cpp"};
        const auto found = argo::fs::list_files_recursive(src_tree, kExts);
        ctx.expect(found.has_value(), "list_files_recursive succeeds");
        if (found) {
            ctx.expect_eq(found->size(), std::size_t{2}, "finds 2 C++ files, ignores README.md");
            if (found->size() == 2) {
                ctx.expect_eq((*found)[0].filename().string(), std::string("a.cppm"),
                              "sorted order [0]");
                ctx.expect_eq((*found)[1].filename().string(), std::string("z.cpp"),
                              "sorted order [1]");
            }
        }

        const auto missing_dir = argo::fs::list_files_recursive(root / "no_such_src", kExts);
        ctx.expect(missing_dir.has_value() && missing_dir->empty(),
                   "list_files_recursive on missing dir returns empty vector");
    }

    // 9. Error cases
    {
        const auto read_missing = argo::fs::read_text_file(root / "nope.txt");
        ctx.expect(!read_missing.has_value(), "read_text_file fails on missing file");

        const auto read_dir = argo::fs::read_text_file(root);
        ctx.expect(!read_dir.has_value(), "read_text_file fails on a directory");

        const auto write_no_parent = argo::fs::write_text_file(root / "no_dir" / "f.txt", "x");
        ctx.expect(!write_no_parent.has_value(),
                   "write_text_file fails when parent directory does not exist");
    }

    return ctx.summary();
}
