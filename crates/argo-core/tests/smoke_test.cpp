import std;
import argo.test;

int main() {
    argo::test::Context ctx;

    // Basic assertion sanity checks
    ctx.expect(1 + 1 == 2, "basic arithmetic");
    ctx.expect_eq(2 * 3, 6, "multiplication");

    // Loop 1A: verify TempDir RAII lifecycle (create on entry, remove on scope exit)
    std::filesystem::path saved_path;
    {
        auto tmp = argo::test::TempDir::create("smoke");
        ctx.expect(tmp.has_value(), "TempDir::create should succeed");
        if (tmp) {
            saved_path = tmp->path();
            ctx.expect(std::filesystem::is_directory(saved_path),
                       "created TempDir should exist as a directory");

            // Verify move semantics: moving `tmp` into `moved` must transfer ownership
            // without deleting the directory prematurely.
            auto moved = std::move(*tmp);
            ctx.expect_eq(moved.path().string(), saved_path.string(),
                          "moved TempDir keeps the same path");
            ctx.expect(std::filesystem::is_directory(saved_path),
                       "directory still exists after move");
        }
    }

    if (!saved_path.empty()) {
        ctx.expect(!std::filesystem::exists(saved_path),
                   "TempDir should remove its directory when leaving scope");
    }

    // Verify move assignment: overwriting `dst` removes its old directory
    // and takes ownership of `src`'s directory.
    std::filesystem::path old_dst_path;
    std::filesystem::path src_path;
    {
        auto dst = argo::test::TempDir::create("dst");
        auto src = argo::test::TempDir::create("src");
        ctx.expect(dst.has_value() && src.has_value(), "both TempDirs should be created");
        if (dst && src) {
            old_dst_path = dst->path();
            src_path = src->path();
            *dst = std::move(*src);
            ctx.expect(!std::filesystem::exists(old_dst_path),
                       "move assignment removes overwritten directory");
            ctx.expect(std::filesystem::is_directory(src_path),
                       "move assignment preserves transferred directory");
        }
    }
    if (!src_path.empty()) {
        ctx.expect(!std::filesystem::exists(src_path),
                   "transferred directory is removed on scope exit");
    }

    return ctx.summary();
}
