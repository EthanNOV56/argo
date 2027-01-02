import std;
import argo.test;
import argo.fs;
import argo.watch;

namespace {

bool contains_filename(std::span<const std::filesystem::path> paths, std::string_view fname) {
    return std::ranges::any_of(
        paths, [fname](const std::filesystem::path& p) { return p.filename().string() == fname; });
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. Glob matching & ignore-filter unit checks
    {
        ctx.expect(argo::watch::glob_match("*.tmp.*", "foo.tmp.123"), "glob matches *.tmp.*");
        ctx.expect(argo::watch::glob_match("a?c", "abc"), "glob matches ?");
        ctx.expect(!argo::watch::glob_match("*.cpp", "main.cppm"), "glob rejects mismatch");

        const argo::watch::WatchOptions defaults{};
        ctx.expect(argo::watch::is_ignored_path(".git/HEAD", defaults), "ignores .git");
        ctx.expect(argo::watch::is_ignored_path("target/debug/app", defaults), "ignores target");
        ctx.expect(argo::watch::is_ignored_path("build/CMakeCache.txt", defaults), "ignores build");
        ctx.expect(argo::watch::is_ignored_path(".argo/config.toml", defaults), "ignores .argo");
        ctx.expect(argo::watch::is_ignored_path(".cache/std/a.pcm", defaults), "ignores .cache");
        ctx.expect(argo::watch::is_ignored_path("src/main.cpp.tmp.99", defaults),
                   "ignores *.tmp.*");
        ctx.expect(argo::watch::is_ignored_path("src/main.cpp.swp", defaults), "ignores *.swp");
        ctx.expect(argo::watch::is_ignored_path("src/main.cpp~", defaults), "ignores *~");
#ifdef _WIN32
        ctx.expect(argo::watch::is_ignored_path(R"(target\debug\app.exe)", defaults),
                   "ignores backslash target path");
#endif
        ctx.expect(!argo::watch::is_ignored_path("src/main.cpp", defaults),
                   "does not ignore src/main.cpp");

        argo::watch::WatchOptions custom;
        custom.extra_ignores = {"*.bak", "generated"};
        ctx.expect(argo::watch::is_ignored_path("src/foo.bak", custom), "ignores custom glob");
        ctx.expect(argo::watch::is_ignored_path("generated/table.cpp", custom),
                   "ignores custom dir glob");

        argo::watch::WatchOptions no_defaults;
        no_defaults.respect_default_ignores = false;
        ctx.expect(!argo::watch::is_ignored_path("target/debug/app", no_defaults),
                   "respect_default_ignores=false allows target");
    }

    // 2. FakeFileWatcher deterministic replay and deduplication
    {
        argo::watch::FakeFileWatcher fake({
            {"/p/src/b.cpp", "/p/src/a.cpp", "/p/src/a.cpp"},
        });
        const auto batch1 = fake.wait_for_batch();
        ctx.expect(batch1.has_value() && batch1->size() == 2, "fake watcher deduplicates batch");
        if (batch1 && batch1->size() == 2) {
            ctx.expect_eq((*batch1)[0].string(), std::string("/p/src/a.cpp"),
                          "fake watcher sorts deterministically");
        }
        const auto batch2 = fake.wait_for_batch();
        ctx.expect(batch2.has_value() && batch2->empty(),
                   "fake watcher returns empty when exhausted");
    }

    // 3. Invalid root rejection
    {
        const std::vector<std::filesystem::path> empty_roots;
        ctx.expect(!argo::watch::wait_for_changes(empty_roots).has_value(),
                   "empty roots returns error");

        const std::vector<std::filesystem::path> missing = {"/nonexistent_argo_watch_dir_12345"};
        ctx.expect(!argo::watch::wait_for_changes(missing).has_value(),
                   "missing root returns error");
    }

    // 4. Real Linux inotify: modify existing file + create new file
    {
        auto tmp = argo::test::TempDir::create("watch-basic");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            const auto src_dir = tmp->path() / "src";
            const auto target_dir = tmp->path() / "target";
            ctx.expect(argo::fs::create_directories(src_dir).has_value(), "created src/");
            ctx.expect(argo::fs::create_directories(target_dir).has_value(), "created target/");
            const auto main_cpp = src_dir / "main.cpp";
            ctx.expect(
                argo::fs::write_text_file(main_cpp, "int main() { return 0; }\n").has_value(),
                "wrote initial main.cpp");

            argo::watch::WatchOptions opts;
            opts.debounce_ms = 60;
            opts.timeout_ms = 3000;

            const std::array<std::filesystem::path, 1> roots = {tmp->path()};
            auto watcher = argo::watch::NativeFileWatcher::create(roots, opts);
            ctx.expect(watcher.has_value(), "NativeFileWatcher::create succeeded");
            if (watcher) {
                // target/ should have been pruned; only root + src should be watched.
                ctx.expect_eq(watcher->watched_dir_count(), std::size_t{2},
                              "target/ pruned from watch descriptors");

                // Modify main.cpp in background thread.
                std::thread writer([main_cpp]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    const auto w =
                        argo::fs::write_text_file(main_cpp, "int main() { return 1; }\n");
                    (void)w;
                });

                const auto changes = watcher->wait_for_batch();
                writer.join();

                ctx.expect(changes.has_value(), "wait_for_batch succeeded on modify");
                if (changes) {
                    ctx.expect(contains_filename(*changes, "main.cpp"),
                               "detected modification of main.cpp");
                }

                // Create a brand new file.
                const auto helper_cpp = src_dir / "helper.cpp";
                std::thread creator([helper_cpp]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    const auto w =
                        argo::fs::write_text_file(helper_cpp, "int helper() { return 7; }\n");
                    (void)w;
                });

                const auto created = watcher->wait_for_batch();
                creator.join();

                ctx.expect(created.has_value(), "wait_for_batch succeeded on create");
                if (created) {
                    ctx.expect(contains_filename(*created, "helper.cpp"),
                               "detected creation of helper.cpp");
                }
            }
        }
    }

    // 5. Real Linux inotify: auto-watch newly created nested subdirectory + file inside
    {
        auto tmp = argo::test::TempDir::create("watch-subdir");
        ctx.expect(tmp.has_value(), "created subdir temp dir");
        if (tmp) {
            const auto src_dir = tmp->path() / "src";
            ctx.expect(argo::fs::create_directories(src_dir).has_value(), "created src/");

            argo::watch::WatchOptions opts;
            opts.debounce_ms = 80;
            opts.timeout_ms = 3000;

            const std::array<std::filesystem::path, 1> roots = {tmp->path()};
            auto watcher = argo::watch::InotifyWatcher::create(roots, opts);
            ctx.expect(watcher.has_value(), "watcher created for subdir test");
            if (watcher) {
                const auto nested_dir = src_dir / "nested";
                const auto nested_file = nested_dir / "mod.cppm";

                std::thread mk([nested_dir, nested_file]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    const auto d = argo::fs::create_directories(nested_dir);
                    (void)d;
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    const auto w = argo::fs::write_text_file(nested_file, "export module mod;\n");
                    (void)w;
                });

                const auto first_batch = watcher->wait_for_batch();
                mk.join();

                ctx.expect(first_batch.has_value(), "subdir creation batch succeeded");
                ctx.expect(watcher->watched_dir_count() >= 3,
                           "newly created subdirectory was auto-watched");

                // Subsequent edit in the newly auto-watched nested dir must also trigger.
                std::thread editor([nested_file]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    const auto w = argo::fs::write_text_file(
                        nested_file, "export module mod;\nexport int x() { return 42; }\n");
                    (void)w;
                });

                const auto second_batch = watcher->wait_for_batch();
                editor.join();

                ctx.expect(second_batch.has_value(), "edit in auto-watched subdir succeeded");
                if (second_batch) {
                    ctx.expect(contains_filename(*second_batch, "mod.cppm"),
                               "detected edit inside newly created subdirectory");
                }
            }
        }
    }

    // 6. Real Linux inotify: debounce coalesces rapid burst into single batch
    {
        auto tmp = argo::test::TempDir::create("watch-debounce");
        ctx.expect(tmp.has_value(), "created debounce temp dir");
        if (tmp) {
            const auto file_a = tmp->path() / "a.cpp";
            const auto file_b = tmp->path() / "b.cpp";
            ctx.expect(argo::fs::write_text_file(file_a, "int a = 0;\n").has_value(), "init a");
            ctx.expect(argo::fs::write_text_file(file_b, "int b = 0;\n").has_value(), "init b");

            argo::watch::WatchOptions opts;
            opts.debounce_ms = 120;
            opts.timeout_ms = 3000;

            const std::array<std::filesystem::path, 1> roots = {tmp->path()};
            auto watcher = argo::watch::InotifyWatcher::create(roots, opts);
            ctx.expect(watcher.has_value(), "debounce watcher created");
            if (watcher) {
                std::thread burst([file_a, file_b]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    for (int i = 1; i <= 4; ++i) {
                        const auto wa =
                            argo::fs::write_text_file(file_a, std::format("int a = {};\n", i));
                        const auto wb =
                            argo::fs::write_text_file(file_b, std::format("int b = {};\n", i));
                        (void)wa;
                        (void)wb;
                        std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    }
                });

                const auto batch = watcher->wait_for_batch();
                burst.join();

                ctx.expect(batch.has_value(), "debounced burst returned cleanly");
                if (batch) {
                    ctx.expect_eq(batch->size(), std::size_t{2},
                                  "8 rapid writes across 2 files coalesced into 2 unique paths");
                    ctx.expect(contains_filename(*batch, "a.cpp"), "burst includes a.cpp");
                    ctx.expect(contains_filename(*batch, "b.cpp"), "burst includes b.cpp");
                }
            }
        }
    }

    // 7. Real Linux inotify: ignored directories (target/, .git/) & temp files produce NO wakeup
    {
        auto tmp = argo::test::TempDir::create("watch-ignore");
        ctx.expect(tmp.has_value(), "created ignore temp dir");
        if (tmp) {
            const auto target_dir = tmp->path() / "target";
            const auto git_dir = tmp->path() / ".git";
            ctx.expect(argo::fs::create_directories(target_dir).has_value(), "created target/");
            ctx.expect(argo::fs::create_directories(git_dir).has_value(), "created .git/");

            argo::watch::WatchOptions opts;
            opts.debounce_ms = 50;
            opts.timeout_ms = 220;

            const std::array<std::filesystem::path, 1> roots = {tmp->path()};
            auto watcher = argo::watch::InotifyWatcher::create(roots, opts);
            ctx.expect(watcher.has_value(), "ignore watcher created");
            if (watcher) {
                const auto root_path = tmp->path();
                std::thread noisy([target_dir, git_dir, root_path]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    const auto w1 = argo::fs::write_text_file(target_dir / "out.o", "obj");
                    const auto w2 = argo::fs::write_text_file(git_dir / "index", "idx");
                    const auto w3 = argo::fs::write_text_file(root_path / "edit.tmp.42", "tmp");
                    const auto w4 = argo::fs::write_text_file(root_path / "main.cpp~", "bak");
                    (void)w1;
                    (void)w2;
                    (void)w3;
                    (void)w4;
                });

                const auto changes = watcher->wait_for_batch();
                noisy.join();

                ctx.expect(changes.has_value() && changes->empty(),
                           "writes to target/, .git/, *.tmp.*, *~ are completely ignored");
            }
        }
    }

    // 8. Real Linux inotify: request_stop wakes poll() promptly
    {
        auto tmp = argo::test::TempDir::create("watch-stop");
        ctx.expect(tmp.has_value(), "created stop temp dir");
        if (tmp) {
            argo::watch::WatchOptions opts;
            opts.debounce_ms = 50;
            opts.timeout_ms = 10000;

            const std::array<std::filesystem::path, 1> roots = {tmp->path()};
            auto watcher = argo::watch::InotifyWatcher::create(roots, opts);
            ctx.expect(watcher.has_value(), "stop watcher created");
            if (watcher) {
                auto* watcher_ptr = &(*watcher);
                const auto t0 = std::chrono::steady_clock::now();
                std::thread stopper([watcher_ptr]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    watcher_ptr->request_stop();
                });

                const auto batch = watcher->wait_for_batch();
                stopper.join();
                const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - t0)
                                            .count();

                ctx.expect(batch.has_value() && batch->empty(),
                           "request_stop returns empty batch cleanly");
                ctx.expect(elapsed_ms < 2000, "request_stop woke poll() promptly");
            }
        }
    }

    return ctx.summary();
}
