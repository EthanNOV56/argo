export module argo.sha256;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.sha256`)
// Pure ISO C++23 streaming SHA-256 implementation conforming to FIPS 180-4.
// ---------------------------------------------------------------------------

export namespace argo::sha256 {

class Sha256Hasher {
  public:
    Sha256Hasher() noexcept = default;

    // Feeds arbitrary bytes into the running digest.
    void update(std::span<const std::byte> data) noexcept;

    // Convenience overload for text/string views.
    void update(std::string_view data) noexcept;

    // Finalizes a copy of the current state and returns the raw 32-byte digest.
    // Non-destructive: calling `finalize()` or `finalize_hex()` does not alter
    // the accumulated state of the hasher.
    [[nodiscard]] std::array<std::uint8_t, 32> finalize() const noexcept;

    // Finalizes a copy of the current state and returns 64 lowercase hex chars.
    [[nodiscard]] std::string finalize_hex() const;

  private:
    void compress_block(const std::uint8_t* block) noexcept;

    std::array<std::uint32_t, 8> state_ = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    std::array<std::uint8_t, 64> block_{};
    std::size_t block_len_ = 0;
    std::uint64_t total_bytes_ = 0;
};

// Computes the 64-character lowercase hexadecimal SHA-256 digest of `data`.
[[nodiscard]] std::string sha256_hex(std::span<const std::byte> data);
[[nodiscard]] std::string sha256_hex(std::string_view data);

// Streams the file at `path` in 64 KiB chunks and returns its lowercase
// hexadecimal SHA-256 digest, or an error string if the file cannot be read.
[[nodiscard]] std::expected<std::string, std::string>
sha256_file(const std::filesystem::path& path);

} // namespace argo::sha256

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::sha256 {

namespace {

// FIPS 180-4 §4.2.2 round constants K[0..63].
constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u,
};

[[nodiscard]] constexpr std::uint32_t load_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24u) | (static_cast<std::uint32_t>(p[1]) << 16u) |
           (static_cast<std::uint32_t>(p[2]) << 8u) | static_cast<std::uint32_t>(p[3]);
}

[[nodiscard]] constexpr std::uint32_t ch(std::uint32_t x, std::uint32_t y,
                                         std::uint32_t z) noexcept {
    return (x & y) ^ (~x & z);
}

[[nodiscard]] constexpr std::uint32_t maj(std::uint32_t x, std::uint32_t y,
                                          std::uint32_t z) noexcept {
    return (x & y) ^ (x & z) ^ (y & z);
}

[[nodiscard]] constexpr std::uint32_t big_sigma0(std::uint32_t x) noexcept {
    return std::rotr(x, 2) ^ std::rotr(x, 13) ^ std::rotr(x, 22);
}

[[nodiscard]] constexpr std::uint32_t big_sigma1(std::uint32_t x) noexcept {
    return std::rotr(x, 6) ^ std::rotr(x, 11) ^ std::rotr(x, 25);
}

[[nodiscard]] constexpr std::uint32_t small_sigma0(std::uint32_t x) noexcept {
    return std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3u);
}

[[nodiscard]] constexpr std::uint32_t small_sigma1(std::uint32_t x) noexcept {
    return std::rotr(x, 17) ^ std::rotr(x, 19) ^ (x >> 10u);
}

} // namespace

void Sha256Hasher::compress_block(const std::uint8_t* block) noexcept {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        w[i] = load_be32(block + i * 4);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        w[i] = small_sigma1(w[i - 2]) + w[i - 7] + small_sigma0(w[i - 15]) + w[i - 16];
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t t1 = h + big_sigma1(e) + ch(e, f, g) + kRoundConstants[i] + w[i];
        const std::uint32_t t2 = big_sigma0(a) + maj(a, b, c);
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256Hasher::update(std::span<const std::byte> data) noexcept {
    total_bytes_ += static_cast<std::uint64_t>(data.size());
    std::size_t offset = 0;

    if (block_len_ > 0) {
        const std::size_t take = std::min(64 - block_len_, data.size());
        for (std::size_t i = 0; i < take; ++i) {
            block_[block_len_ + i] = std::to_integer<std::uint8_t>(data[i]);
        }
        block_len_ += take;
        offset += take;
        if (block_len_ == 64) {
            compress_block(block_.data());
            block_len_ = 0;
        }
    }

    while (data.size() - offset >= 64) {
        std::array<std::uint8_t, 64> chunk{};
        for (std::size_t i = 0; i < 64; ++i) {
            chunk[i] = std::to_integer<std::uint8_t>(data[offset + i]);
        }
        compress_block(chunk.data());
        offset += 64;
    }

    while (offset < data.size()) {
        block_[block_len_++] = std::to_integer<std::uint8_t>(data[offset++]);
    }
}

void Sha256Hasher::update(std::string_view data) noexcept {
    update(std::as_bytes(std::span{data.data(), data.size()}));
}

std::array<std::uint8_t, 32> Sha256Hasher::finalize() const noexcept {
    Sha256Hasher copy = *this;
    const std::uint64_t bit_len = copy.total_bytes_ * 8u;

    // Append mandatory 0x80 padding bit.
    copy.block_[copy.block_len_++] = 0x80u;

    // If fewer than 8 bytes remain for the 64-bit bit-length trailer, finish
    // this block with zeros and start a fresh final block.
    if (copy.block_len_ > 56) {
        for (std::size_t i = copy.block_len_; i < 64; ++i) {
            copy.block_[i] = 0u;
        }
        copy.compress_block(copy.block_.data());
        copy.block_len_ = 0;
    }

    for (std::size_t i = copy.block_len_; i < 56; ++i) {
        copy.block_[i] = 0u;
    }

    for (std::size_t i = 0; i < 8; ++i) {
        const unsigned int shift = static_cast<unsigned int>(56u - i * 8u);
        copy.block_[56 + i] = static_cast<std::uint8_t>((bit_len >> shift) & 0xffu);
    }
    copy.compress_block(copy.block_.data());

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        const std::uint32_t word = copy.state_[i];
        digest[i * 4 + 0] = static_cast<std::uint8_t>((word >> 24u) & 0xffu);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((word >> 16u) & 0xffu);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((word >> 8u) & 0xffu);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(word & 0xffu);
    }
    return digest;
}

std::string Sha256Hasher::finalize_hex() const {
    constexpr std::string_view kHex = "0123456789abcdef";
    const auto digest = finalize();
    std::string out;
    out.reserve(64);
    for (const std::uint8_t byte : digest) {
        out.push_back(kHex[(byte >> 4u) & 0x0fu]);
        out.push_back(kHex[byte & 0x0fu]);
    }
    return out;
}

std::string sha256_hex(std::span<const std::byte> data) {
    Sha256Hasher hasher;
    hasher.update(data);
    return hasher.finalize_hex();
}

std::string sha256_hex(std::string_view data) {
    Sha256Hasher hasher;
    hasher.update(data);
    return hasher.finalize_hex();
}

std::expected<std::string, std::string> sha256_file(const std::filesystem::path& path) {
    std::error_code ec;
    const bool is_dir = std::filesystem::is_directory(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory) {
        return std::unexpected(
            std::format("failed to inspect '{}': {}", path.string(), ec.message()));
    }
    if (is_dir) {
        return std::unexpected(std::format("'{}' is a directory", path.string()));
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(std::format("failed to open '{}'", path.string()));
    }

    Sha256Hasher hasher;
    constexpr std::size_t kChunkSize = 65536;
    std::array<char, kChunkSize> buf{};
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize count = in.gcount();
        if (count > 0) {
            hasher.update(std::as_bytes(std::span{buf.data(), static_cast<std::size_t>(count)}));
        }
    }
    if (in.bad()) {
        return std::unexpected(std::format("failed to read '{}'", path.string()));
    }

    return hasher.finalize_hex();
}

} // namespace argo::sha256
