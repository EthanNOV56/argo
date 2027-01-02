import std;
import argo.test;
import argo.sha256;
import argo.fs;
import argo.process;
import argo.process.native;

int main() {
    argo::test::Context ctx;

    // 1. Official NIST FIPS 180-4 test vectors
    ctx.expect_eq(argo::sha256::sha256_hex(""),
                  std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
                  "NIST empty string");
    ctx.expect_eq(argo::sha256::sha256_hex("abc"),
                  std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
                  "NIST 'abc'");
    ctx.expect_eq(
        argo::sha256::sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
        std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
        "NIST 448-bit (56-byte padding boundary)");
    ctx.expect_eq(
        argo::sha256::sha256_hex("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
                                 "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu"),
        std::string("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"),
        "NIST 896-bit (112-byte multi-block)");
    {
        const std::string one_million_a(1'000'000, 'a');
        ctx.expect_eq(
            argo::sha256::sha256_hex(one_million_a),
            std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"),
            "NIST 1,000,000 'a's");
    }

    // 2. Streaming chunked updates & block-boundary lengths (55, 56, 63, 64, 65)
    for (const std::size_t len : {std::size_t{55}, std::size_t{56}, std::size_t{63},
                                  std::size_t{64}, std::size_t{65}, std::size_t{193}}) {
        std::string payload;
        payload.reserve(len);
        for (std::size_t i = 0; i < len; ++i) {
            payload.push_back(static_cast<char>('a' + (i % 26)));
        }
        const std::string one_shot = argo::sha256::sha256_hex(payload);

        argo::sha256::Sha256Hasher by_one;
        for (const char c : payload) {
            by_one.update(std::string_view(&c, 1));
        }
        ctx.expect_eq(by_one.finalize_hex(), one_shot, "1-byte streaming matches one-shot");

        argo::sha256::Sha256Hasher by_thirteen;
        for (std::size_t off = 0; off < payload.size(); off += 13) {
            const std::size_t n = std::min(std::size_t{13}, payload.size() - off);
            by_thirteen.update(std::string_view(payload.data() + off, n));
        }
        ctx.expect_eq(by_thirteen.finalize_hex(), one_shot, "13-byte streaming matches one-shot");
    }

    // 3. Non-destructive finalize_hex()
    {
        argo::sha256::Sha256Hasher hasher;
        hasher.update("ab");
        const std::string mid1 = hasher.finalize_hex();
        const std::string mid2 = hasher.finalize_hex();
        ctx.expect_eq(mid1, mid2, "finalize_hex is idempotent");
        hasher.update("c");
        ctx.expect_eq(hasher.finalize_hex(), argo::sha256::sha256_hex("abc"),
                      "update after finalize_hex continues hashing cleanly");
    }

    // 4. sha256_file streaming (> 64 KiB) + error cases + cross-check with `sha256sum`
    {
        const auto tmp = argo::test::TempDir::create("sha256");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            const auto empty_path = tmp->path() / "empty.bin";
            ctx.expect(argo::fs::write_text_file(empty_path, "").has_value(), "wrote empty file");
            const auto empty_hash = argo::sha256::sha256_file(empty_path);
            ctx.expect(empty_hash.has_value(), "sha256_file succeeds on empty file");
            if (empty_hash) {
                ctx.expect_eq(
                    *empty_hash,
                    std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
                    "empty file digest matches NIST empty vector");
            }

            // Write a 200 KiB deterministic binary file spanning multiple 64 KiB read chunks.
            std::string big_data;
            big_data.resize(200'000);
            for (std::size_t i = 0; i < big_data.size(); ++i) {
                big_data[i] = static_cast<char>((i * 31u + 17u) & 0xffu);
            }
            const auto big_path = tmp->path() / "large.bin";
            ctx.expect(argo::fs::write_text_file(big_path, big_data).has_value(),
                       "wrote 200 KiB binary file");

            const auto big_hash = argo::sha256::sha256_file(big_path);
            ctx.expect(big_hash.has_value(), "sha256_file succeeds on 200 KiB file");
            if (big_hash) {
                ctx.expect_eq(*big_hash, argo::sha256::sha256_hex(big_data),
                              "sha256_file matches in-memory sha256_hex");

                // Cross-check against host OS SHA-256 reference oracle.
                argo::process::NativeProcessRunner runner;
#ifdef _WIN32
                const auto oracle = runner.run(argo::process::CommandSpec{
                    {"certutil", "-hashfile", big_path.string(), "SHA256"},
                    std::nullopt,
                    /*capture_output=*/true});
                ctx.expect(oracle.has_value() && oracle->exit_code == 0,
                           "host certutil -hashfile SHA256 reference oracle runs");
                if (oracle && oracle->exit_code == 0) {
                    // Extract the 64-hex-character digest line from certutil output.
                    std::string oracle_hex;
                    std::string_view rem(oracle->output);
                    while (!rem.empty()) {
                        const auto nl = rem.find('\n');
                        const auto line =
                            (nl == std::string_view::npos) ? rem : rem.substr(0, nl);
                        rem = (nl == std::string_view::npos) ? std::string_view{}
                                                             : rem.substr(nl + 1);
                        std::string hex;
                        bool all_hex = true;
                        for (const char ch : line) {
                            if (ch == ' ' || ch == '\t' || ch == '\r') {
                                continue;
                            }
                            if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')) {
                                hex.push_back(ch);
                            } else if (ch >= 'A' && ch <= 'F') {
                                hex.push_back(static_cast<char>(ch - 'A' + 'a'));
                            } else {
                                all_hex = false;
                                break;
                            }
                        }
                        if (all_hex && hex.size() == 64) {
                            oracle_hex = std::move(hex);
                            break;
                        }
                    }
                    ctx.expect_eq(*big_hash, oracle_hex,
                                  "sha256_file matches host certutil SHA256 oracle");
                }
#else
                const auto oracle = runner.run(argo::process::CommandSpec{
                    {"sha256sum", big_path.string()}, std::nullopt, /*capture_output=*/true});
                ctx.expect(oracle.has_value() && oracle->exit_code == 0,
                           "host sha256sum reference oracle runs");
                if (oracle && oracle->exit_code == 0) {
                    const std::string oracle_hex = oracle->output.substr(0, 64);
                    ctx.expect_eq(*big_hash, oracle_hex,
                                  "sha256_file matches host sha256sum oracle");
                }
#endif
            }

            // Error cases: missing file and directory
            const auto missing = argo::sha256::sha256_file(tmp->path() / "does-not-exist.bin");
            ctx.expect(!missing.has_value(), "sha256_file fails on missing file");

            const auto dir_res = argo::sha256::sha256_file(tmp->path());
            ctx.expect(!dir_res.has_value(), "sha256_file fails on directory");
        }
    }

    return ctx.summary();
}
