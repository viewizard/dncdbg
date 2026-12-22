// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <miniz/miniz.h>
#include <string>
#include <vector>

// third-party/miniz/miniz_export.h defines MINIZ_NO_DEFLATE_APIS and
// MINIZ_NO_ARCHIVE_APIS, so only the checksum, version and inflate APIs are
// available in this build. The compressed vectors below were produced with
// zlib (level 9 for "hello hello hello hello", stored blocks for "abc").

namespace
{

const unsigned char *AsBytes(const std::string &s)
{
    return reinterpret_cast<const unsigned char *>(s.data());
}

std::string AsString(const unsigned char *pData, size_t size)
{
    return std::string(reinterpret_cast<const char *>(pData), size);
}

// Builds a raw deflate stored block (RFC 1951, section 3.2.4).
std::vector<unsigned char> StoredBlock(const std::string &data, bool final)
{
    const auto len = static_cast<uint16_t>(data.size());
    const auto nlen = static_cast<uint16_t>(~len);

    std::vector<unsigned char> out;
    out.push_back(final ? 0x01 : 0x00);
    out.push_back(static_cast<unsigned char>(len & 0xFF));
    out.push_back(static_cast<unsigned char>(len >> 8));
    out.push_back(static_cast<unsigned char>(nlen & 0xFF));
    out.push_back(static_cast<unsigned char>(nlen >> 8));
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

// zlib-wrapped version of a raw deflate stream: 2-byte header + data + big-endian Adler-32.
std::vector<unsigned char> ZlibWrap(const std::vector<unsigned char> &raw, const std::string &plain, unsigned char h0,
                                    unsigned char h1)
{
    const uint32_t adler = static_cast<uint32_t>(mz_adler32(MZ_ADLER32_INIT, AsBytes(plain), plain.size()));

    std::vector<unsigned char> out;
    out.push_back(h0);
    out.push_back(h1);
    out.insert(out.end(), raw.begin(), raw.end());
    out.push_back(static_cast<unsigned char>(adler >> 24));
    out.push_back(static_cast<unsigned char>(adler >> 16));
    out.push_back(static_cast<unsigned char>(adler >> 8));
    out.push_back(static_cast<unsigned char>(adler));
    return out;
}

const std::string kHello = "hello hello hello hello";

// zlib.compress(kHello, 9)
const std::vector<unsigned char> kZlibHello = {
    0x78, 0xda, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01, 0x68, 0x03, 0x08, 0xb1,
};

// zlib.compressobj(9, DEFLATED, -15) output for kHello (raw deflate, no header/trailer)
const std::vector<unsigned char> kRawHello = {
    0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01,
};

// Decompresses |input| as raw deflate with mz_inflate() and returns the status.
// |output| is sized to |out_capacity| and trimmed to the number of bytes produced.
int InflateRawStream(const std::vector<unsigned char> &input, size_t out_capacity, std::vector<unsigned char> &output)
{
    mz_stream stream{};
    EXPECT_EQ(mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS), MZ_OK);

    output.assign(out_capacity, 0);
    stream.next_in = input.data();
    stream.avail_in = static_cast<unsigned int>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<unsigned int>(output.size());

    const int status = mz_inflate(&stream, MZ_FINISH);
    output.resize(static_cast<size_t>(stream.total_out));
    EXPECT_EQ(mz_inflateEnd(&stream), MZ_OK);
    return status;
}

} // unnamed namespace

TEST(MinizTest, VersionMatchesHeaderMacro)
{
    EXPECT_STREQ(mz_version(), MZ_VERSION);
}

TEST(MinizTest, Crc32InitialValueAndEmptyInput)
{
    EXPECT_EQ(MZ_CRC32_INIT, 0);
    EXPECT_EQ(mz_crc32(MZ_CRC32_INIT, nullptr, 0), static_cast<mz_ulong>(MZ_CRC32_INIT));
    EXPECT_EQ(mz_crc32(MZ_CRC32_INIT, AsBytes(""), 0), static_cast<mz_ulong>(MZ_CRC32_INIT));
}

TEST(MinizTest, Crc32CheckValue)
{
    // Standard CRC-32 (IEEE 802.3) check value
    const std::string text = "123456789";
    EXPECT_EQ(mz_crc32(MZ_CRC32_INIT, AsBytes(text), text.size()), static_cast<mz_ulong>(0xCBF43926U));
}

TEST(MinizTest, Crc32IsIncremental)
{
    const std::string text = "123456789";
    const mz_ulong head = mz_crc32(MZ_CRC32_INIT, AsBytes(text), 5);
    const mz_ulong full = mz_crc32(head, AsBytes(text) + 5, text.size() - 5);
    EXPECT_EQ(full, mz_crc32(MZ_CRC32_INIT, AsBytes(text), text.size()));
}

TEST(MinizTest, Adler32InitialValueAndEmptyInput)
{
    EXPECT_EQ(MZ_ADLER32_INIT, 1);
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, nullptr, 0), static_cast<mz_ulong>(MZ_ADLER32_INIT));
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, AsBytes(""), 0), static_cast<mz_ulong>(MZ_ADLER32_INIT));
}

TEST(MinizTest, Adler32KnownValues)
{
    const std::string wiki = "Wikipedia";
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, AsBytes(wiki), wiki.size()), static_cast<mz_ulong>(0x11E60398U));

    const std::string abc = "abc";
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, AsBytes(abc), abc.size()), static_cast<mz_ulong>(0x024D0127U));
}

TEST(MinizTest, UncompressZlibStream)
{
    std::vector<unsigned char> out(64, 0);
    mz_ulong out_len = static_cast<mz_ulong>(out.size());

    const int status = mz_uncompress(out.data(), &out_len, kZlibHello.data(), static_cast<mz_ulong>(kZlibHello.size()));

    EXPECT_EQ(status, MZ_OK);
    EXPECT_EQ(AsString(out.data(), out_len), kHello);
}

TEST(MinizTest, UncompressStoredZlibStream)
{
    const std::string plain = "abc";
    const auto stream = ZlibWrap(StoredBlock(plain, true), plain, 0x78, 0x01);

    std::vector<unsigned char> out(16, 0);
    mz_ulong out_len = static_cast<mz_ulong>(out.size());

    EXPECT_EQ(mz_uncompress(out.data(), &out_len, stream.data(), static_cast<mz_ulong>(stream.size())), MZ_OK);
    EXPECT_EQ(AsString(out.data(), out_len), plain);
}

TEST(MinizTest, UncompressDetectsAdler32Mismatch)
{
    auto corrupted = kZlibHello;
    corrupted.back() ^= 0xFF;

    std::vector<unsigned char> out(64, 0);
    mz_ulong out_len = static_cast<mz_ulong>(out.size());

    EXPECT_EQ(mz_uncompress(out.data(), &out_len, corrupted.data(), static_cast<mz_ulong>(corrupted.size())),
              MZ_DATA_ERROR);
}

TEST(MinizTest, UncompressTruncatedInputReportsDataError)
{
    // mz_uncompress2() maps MZ_BUF_ERROR to MZ_DATA_ERROR when all input has been consumed.
    std::vector<unsigned char> out(64, 0);
    mz_ulong out_len = static_cast<mz_ulong>(out.size());

    EXPECT_EQ(mz_uncompress(out.data(), &out_len, kZlibHello.data(), 8), MZ_DATA_ERROR);
}

TEST(MinizTest, InflateRawStreamDecompressesFixedHuffmanData)
{
    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(kRawHello, 64, out), MZ_STREAM_END);
    EXPECT_EQ(AsString(out.data(), out.size()), kHello);
}

TEST(MinizTest, InflateRawStreamDecodesStoredBlock)
{
    const std::string plain = "abc";

    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(StoredBlock(plain, true), 16, out), MZ_STREAM_END);
    EXPECT_EQ(AsString(out.data(), out.size()), plain);
}

TEST(MinizTest, InflateRawStreamRejectsReservedBlockType)
{
    // BFINAL=1, BTYPE=11 (reserved) is invalid per RFC 1951
    const std::vector<unsigned char> input = {0x07};

    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(input, 16, out), MZ_DATA_ERROR);
}

TEST(MinizTest, InflateByteByByteWithNoFlush)
{
    std::vector<unsigned char> out(64, 0);

    mz_stream stream{};
    ASSERT_EQ(mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS), MZ_OK);
    stream.next_out = out.data();
    stream.avail_out = static_cast<unsigned int>(out.size());

    int status = MZ_OK;
    for (size_t i = 0; i < kRawHello.size() && status != MZ_STREAM_END; ++i)
    {
        stream.next_in = kRawHello.data() + i;
        stream.avail_in = 1;
        status = mz_inflate(&stream, MZ_NO_FLUSH);
        ASSERT_TRUE(status == MZ_OK || status == MZ_STREAM_END) << "status=" << status << " at byte " << i;
    }

    EXPECT_EQ(status, MZ_STREAM_END);
    EXPECT_EQ(AsString(out.data(), stream.total_out), kHello);
    EXPECT_EQ(mz_inflateEnd(&stream), MZ_OK);
}

TEST(MinizTest, TinflDecompressToHeapZlibStream)
{
    size_t out_len = 0;
    void *pHeap =
        tinfl_decompress_mem_to_heap(kZlibHello.data(), kZlibHello.size(), &out_len, TINFL_FLAG_PARSE_ZLIB_HEADER);
    ASSERT_NE(pHeap, nullptr);

    EXPECT_EQ(AsString(static_cast<const unsigned char *>(pHeap), out_len), kHello);
    mz_free(pHeap);
}

TEST(MinizTest, TinflDecompressToHeapRawStream)
{
    size_t out_len = 0;
    void *pHeap = tinfl_decompress_mem_to_heap(kRawHello.data(), kRawHello.size(), &out_len, 0);
    ASSERT_NE(pHeap, nullptr);

    EXPECT_EQ(AsString(static_cast<const unsigned char *>(pHeap), out_len), kHello);
    mz_free(pHeap);
}

TEST(MinizTest, TinflDecompressToHeapFailsOnInvalidData)
{
    const std::vector<unsigned char> input = {0x07};

    size_t out_len = 0;
    EXPECT_EQ(tinfl_decompress_mem_to_heap(input.data(), input.size(), &out_len, 0), nullptr);
}

TEST(MinizTest, TinflDecompressesMultipleStoredBlocks)
{
    // Stored blocks hold at most 65535 bytes each, so 70000 bytes need two blocks.
    std::string payload(70000, '\0');
    for (size_t i = 0; i < payload.size(); ++i)
    {
        payload[i] = static_cast<char>(i % 251);
    }

    auto input = StoredBlock(payload.substr(0, 65535), false);
    const auto tail = StoredBlock(payload.substr(65535), true);
    input.insert(input.end(), tail.begin(), tail.end());

    size_t out_len = 0;
    void *pHeap = tinfl_decompress_mem_to_heap(input.data(), input.size(), &out_len, 0);
    ASSERT_NE(pHeap, nullptr);

    EXPECT_EQ(out_len, payload.size());
    EXPECT_EQ(std::memcmp(pHeap, payload.data(), payload.size()), 0);
    mz_free(pHeap);
}
