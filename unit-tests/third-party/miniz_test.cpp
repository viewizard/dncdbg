// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover the miniz API available in this build: the version string, the CRC-32 and
// Adler-32 checksums, the zlib-style inflate API and the low-level tinfl decompression helpers.
// third-party/miniz/miniz_export.h defines MINIZ_NO_DEFLATE_APIS and MINIZ_NO_ARCHIVE_APIS, so the
// compression and archive APIs are not compiled in.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <miniz/miniz.h>
#include <string>
#include <string_view>
#include <vector>

namespace
{

// -----------------------------------------------------------------------------
// Test data and helpers
// -----------------------------------------------------------------------------

// Returns a byte pointer to the characters of the text.
const unsigned char *AsBytes(std::string_view text)
{
    return reinterpret_cast<const unsigned char *>(text.data());
}

// Returns a view of size bytes starting at pData.
std::string_view AsStringView(const unsigned char *pData, size_t size)
{
    return {reinterpret_cast<const char *>(pData), size};
}

// Appends the decompressed chunk to the string passed as pUser.
int CollectChunk(const void *pBuf, int len, void *pUser)
{
    static_cast<std::string *>(pUser)->append(static_cast<const char *>(pBuf), static_cast<size_t>(len));
    return 1;
}

// Rejects the first decompressed chunk, which stops the decompression.
int RejectChunk(const void * /*pBuf*/, int /*len*/, void * /*pUser*/)
{
    return 0;
}

// Stored blocks cannot hold more than 65535 bytes, because the block header stores the length as a
// 16-bit value.
constexpr size_t maxStoredBlockSize = 65535;

// Number of bits in a byte and the mask of a byte. The 16-bit length and its one's complement in a stored
// block header are stored as two little-endian bytes each.
constexpr unsigned int bitsPerByte = 8;
constexpr unsigned int byteMask = 0xFF;

// Size of the output buffer of the tests: it holds every decompressed output of the tests.
constexpr size_t outputBufferSize = 64;

// The payload of the multi-block test is a byte pattern that does not repeat within a block.
constexpr unsigned int payloadPatternModulus = 251;

// Number of bytes of the zlib stream of helloText, that is, the size of the zlibHelloStream array.
constexpr size_t helloStreamSize = 16;

// Bytes that follow the zlib stream in the tests that check that the bytes after the stream stay unconsumed.
constexpr std::array<unsigned char, 2> trailingBytes{0xAA, 0xBB};

// Builds a raw deflate stored block (RFC 1951, section 3.2.4). The data must not be longer than
// maxStoredBlockSize bytes.
std::vector<unsigned char> StoredBlock(std::string_view data, bool isFinal)
{
    const auto len = static_cast<uint16_t>(data.size());
    const auto nlen = static_cast<uint16_t>(~len);

    std::vector<unsigned char> out;
    out.push_back(isFinal ? 0x01 : 0x00);
    out.push_back(static_cast<unsigned char>(len & byteMask));
    out.push_back(static_cast<unsigned char>(len >> bitsPerByte));
    out.push_back(static_cast<unsigned char>(nlen & byteMask));
    out.push_back(static_cast<unsigned char>(nlen >> bitsPerByte));
    out.insert(out.end(), data.cbegin(), data.cend());
    return out;
}

constexpr std::string_view helloText = "hello hello hello hello";

// zlib.compress(helloText, 9)
constexpr std::array<unsigned char, helloStreamSize> zlibHelloStream{
    0x78, 0xda, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01, 0x68, 0x03, 0x08, 0xb1,
};

// zlib.compressobj(9, DEFLATED, -15) output for helloText: raw deflate with no header and no trailer.
constexpr std::array<unsigned char, 10> rawHelloStream{
    0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01,
};

// zlib.compress("abc", 0): a zlib header, one final stored block and the big-endian Adler-32
// checksum 0x024D0127 of "abc".
constexpr std::array<unsigned char, 14> zlibStoredAbcStream{
    0x78, 0x01, 0x01, 0x03, 0x00, 0xfc, 0xff, 0x61, 0x62, 0x63, 0x02, 0x4d, 0x01, 0x27,
};

// BFINAL=1, BTYPE=11 (reserved): an invalid block header according to RFC 1951.
constexpr std::array<unsigned char, 1> reservedBlockHeader{0x07};

// Decompresses the inputSize bytes at pInput as raw deflate with mz_inflate() and returns the
// status. The output vector is resized to outCapacity and then trimmed to the number of bytes that
// the inflater produced.
int InflateRawStream(const unsigned char *pInput, size_t inputSize, size_t outCapacity,
                     std::vector<unsigned char> &output)
{
    mz_stream stream{};
    const int initStatus = mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS);
    EXPECT_EQ(initStatus, MZ_OK);
    if (initStatus != MZ_OK)
    {
        return initStatus;
    }

    output.assign(outCapacity, 0);
    stream.next_in = pInput;
    stream.avail_in = static_cast<unsigned int>(inputSize);
    stream.next_out = output.data();
    stream.avail_out = static_cast<unsigned int>(output.size());

    const int status = mz_inflate(&stream, MZ_FINISH);
    output.resize(static_cast<size_t>(stream.total_out));
    EXPECT_EQ(mz_inflateEnd(&stream), MZ_OK);
    return status;
}

} // unnamed namespace

// -----------------------------------------------------------------------------
// Version
// -----------------------------------------------------------------------------

TEST(MinizTest, VersionMatchesHeaderMacro)
{
    EXPECT_STREQ(mz_version(), MZ_VERSION);
}

// -----------------------------------------------------------------------------
// Checksums
// -----------------------------------------------------------------------------

TEST(MinizTest, Crc32InitialValueAndEmptyInput)
{
    EXPECT_EQ(MZ_CRC32_INIT, 0);
    EXPECT_EQ(mz_crc32(MZ_CRC32_INIT, nullptr, 0), static_cast<mz_ulong>(MZ_CRC32_INIT));
    EXPECT_EQ(mz_crc32(MZ_CRC32_INIT, AsBytes(""), 0), static_cast<mz_ulong>(MZ_CRC32_INIT));
}

TEST(MinizTest, Crc32CheckValue)
{
    // The standard CRC-32 check value is the checksum of "123456789".
    constexpr std::string_view text = "123456789";
    EXPECT_EQ(mz_crc32(MZ_CRC32_INIT, AsBytes(text), text.size()), static_cast<mz_ulong>(0xCBF43926U));
}

TEST(MinizTest, Crc32SingleByteValue)
{
    constexpr std::string_view text = "a";
    EXPECT_EQ(mz_crc32(MZ_CRC32_INIT, AsBytes(text), text.size()), static_cast<mz_ulong>(0xE8B7BE43U));
}

TEST(MinizTest, Crc32IsIncremental)
{
    constexpr std::string_view text = "123456789";
    constexpr size_t split = 5;
    const mz_ulong head = mz_crc32(MZ_CRC32_INIT, AsBytes(text), split);
    const mz_ulong full = mz_crc32(head, AsBytes(text) + split, text.size() - split);
    EXPECT_EQ(full, mz_crc32(MZ_CRC32_INIT, AsBytes(text), text.size()));
}

TEST(MinizTest, Adler32InitialValueAndEmptyInput)
{
    EXPECT_EQ(MZ_ADLER32_INIT, 1);
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, nullptr, 0), static_cast<mz_ulong>(MZ_ADLER32_INIT));
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, AsBytes(""), 0), static_cast<mz_ulong>(MZ_ADLER32_INIT));
    // A null pointer returns the initial value even when a different checksum is passed in.
    EXPECT_EQ(mz_adler32(0x12345678UL, nullptr, 0), static_cast<mz_ulong>(MZ_ADLER32_INIT));
}

TEST(MinizTest, Adler32KnownValues)
{
    // The Adler-32 of "Wikipedia" and of "abc".
    constexpr std::string_view wikipedia = "Wikipedia";
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, AsBytes(wikipedia), wikipedia.size()), static_cast<mz_ulong>(0x11E60398U));

    constexpr std::string_view abc = "abc";
    EXPECT_EQ(mz_adler32(MZ_ADLER32_INIT, AsBytes(abc), abc.size()), static_cast<mz_ulong>(0x024D0127U));
}

TEST(MinizTest, Adler32IsIncremental)
{
    constexpr std::string_view text = "Wikipedia";
    constexpr size_t split = 4;
    const mz_ulong head = mz_adler32(MZ_ADLER32_INIT, AsBytes(text), split);
    const mz_ulong full = mz_adler32(head, AsBytes(text) + split, text.size() - split);
    EXPECT_EQ(full, mz_adler32(MZ_ADLER32_INIT, AsBytes(text), text.size()));
}

// -----------------------------------------------------------------------------
// Zlib-style inflate API
// -----------------------------------------------------------------------------

TEST(MinizTest, UncompressZlibStream)
{
    std::vector<unsigned char> out(outputBufferSize, 0);
    auto outLen = static_cast<mz_ulong>(out.size());

    const int status =
        mz_uncompress(out.data(), &outLen, zlibHelloStream.data(), static_cast<mz_ulong>(zlibHelloStream.size()));

    EXPECT_EQ(status, MZ_OK);
    EXPECT_EQ(AsStringView(out.data(), outLen), helloText);
}

TEST(MinizTest, UncompressStoredZlibStream)
{
    std::vector<unsigned char> out(helloStreamSize, 0);
    auto outLen = static_cast<mz_ulong>(out.size());

    const int status = mz_uncompress(out.data(), &outLen, zlibStoredAbcStream.data(),
                                     static_cast<mz_ulong>(zlibStoredAbcStream.size()));

    EXPECT_EQ(status, MZ_OK);
    EXPECT_EQ(AsStringView(out.data(), outLen), "abc");
}

TEST(MinizTest, UncompressDetectsAdler32Mismatch)
{
    // The last four bytes of a zlib stream hold the big-endian Adler-32 checksum of the data.
    std::array<unsigned char, helloStreamSize> corrupted = zlibHelloStream;
    corrupted.back() ^= byteMask;

    std::vector<unsigned char> out(outputBufferSize, 0);
    auto outLen = static_cast<mz_ulong>(out.size());

    EXPECT_EQ(mz_uncompress(out.data(), &outLen, corrupted.data(), static_cast<mz_ulong>(corrupted.size())),
              MZ_DATA_ERROR);
}

TEST(MinizTest, UncompressDetectsInvalidZlibHeader)
{
    // The FCHECK bits of the second header byte must make the header a multiple of 31.
    std::array<unsigned char, helloStreamSize> corrupted = zlibHelloStream;
    corrupted.at(1) = 0x00;

    std::vector<unsigned char> out(outputBufferSize, 0);
    auto outLen = static_cast<mz_ulong>(out.size());

    EXPECT_EQ(mz_uncompress(out.data(), &outLen, corrupted.data(), static_cast<mz_ulong>(corrupted.size())),
              MZ_DATA_ERROR);
}

TEST(MinizTest, UncompressTruncatedInputReportsDataError)
{
    // The truncated input holds the zlib header and only a part of the deflate data. mz_uncompress2()
    // maps MZ_BUF_ERROR to MZ_DATA_ERROR when the whole input has been consumed.
    constexpr size_t truncatedSize = 8;

    std::vector<unsigned char> out(outputBufferSize, 0);
    auto outLen = static_cast<mz_ulong>(out.size());

    EXPECT_EQ(mz_uncompress(out.data(), &outLen, zlibHelloStream.data(), static_cast<mz_ulong>(truncatedSize)),
              MZ_DATA_ERROR);
}

TEST(MinizTest, UncompressReportsBufErrorWhenOutputIsTooSmall)
{
    std::vector<unsigned char> out(helloText.size() - 1, 0);
    auto outLen = static_cast<mz_ulong>(out.size());

    EXPECT_EQ(mz_uncompress(out.data(), &outLen, zlibHelloStream.data(), static_cast<mz_ulong>(zlibHelloStream.size())),
              MZ_BUF_ERROR);
}

TEST(MinizTest, Uncompress2ReportsConsumedInputLength)
{
    // Bytes that follow the zlib stream are not part of the compressed data and stay unconsumed.
    std::vector<unsigned char> input(zlibHelloStream.cbegin(), zlibHelloStream.cend());
    input.insert(input.end(), trailingBytes.cbegin(), trailingBytes.cend());

    std::vector<unsigned char> out(outputBufferSize, 0);
    auto outLen = static_cast<mz_ulong>(out.size());
    auto srcLen = static_cast<mz_ulong>(input.size());

    EXPECT_EQ(mz_uncompress2(out.data(), &outLen, input.data(), &srcLen), MZ_OK);
    EXPECT_EQ(AsStringView(out.data(), outLen), helloText);
    EXPECT_EQ(srcLen, static_cast<mz_ulong>(zlibHelloStream.size()));
}

TEST(MinizTest, InflateInitRejectsInvalidArguments)
{
    EXPECT_EQ(mz_inflateInit2(nullptr, MZ_DEFAULT_WINDOW_BITS), MZ_STREAM_ERROR);

    // miniz accepts only the default window size, with or without the zlib wrapper.
    mz_stream stream{};
    EXPECT_EQ(mz_inflateInit2(&stream, 8), MZ_PARAM_ERROR);
    EXPECT_EQ(mz_inflateInit2(&stream, 0), MZ_PARAM_ERROR);
}

TEST(MinizTest, InflateRawStreamDecompressesFixedHuffmanData)
{
    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(rawHelloStream.data(), rawHelloStream.size(), 64, out), MZ_STREAM_END);
    EXPECT_EQ(AsStringView(out.data(), out.size()), helloText);
}

TEST(MinizTest, InflateRawStreamDecodesStoredBlock)
{
    constexpr std::string_view plain = "abc";
    const std::vector<unsigned char> input = StoredBlock(plain, true);

    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(input.data(), input.size(), 16, out), MZ_STREAM_END);
    EXPECT_EQ(AsStringView(out.data(), out.size()), plain);
}

TEST(MinizTest, InflateRawStreamSucceedsWithExactOutputSize)
{
    // MZ_FINISH on the first mz_inflate() call expects the output buffer to hold all of the
    // decompressed data.
    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(rawHelloStream.data(), rawHelloStream.size(), helloText.size(), out), MZ_STREAM_END);
    EXPECT_EQ(AsStringView(out.data(), out.size()), helloText);
}

TEST(MinizTest, InflateRawStreamReportsBufErrorWhenOutputIsTooSmall)
{
    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(rawHelloStream.data(), rawHelloStream.size(), helloText.size() - 1, out), MZ_BUF_ERROR);
    EXPECT_LT(out.size(), helloText.size());
}

TEST(MinizTest, InflateRawStreamRejectsReservedBlockType)
{
    std::vector<unsigned char> out;
    EXPECT_EQ(InflateRawStream(reservedBlockHeader.data(), reservedBlockHeader.size(), 16, out), MZ_DATA_ERROR);
}

TEST(MinizTest, InflateByteByByteWithNoFlush)
{
    std::vector<unsigned char> out(outputBufferSize, 0);

    mz_stream stream{};
    ASSERT_EQ(mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS), MZ_OK);
    stream.next_out = out.data();
    stream.avail_out = static_cast<unsigned int>(out.size());

    int status = MZ_OK;
    for (size_t i = 0; i < rawHelloStream.size() && status != MZ_STREAM_END; ++i)
    {
        stream.next_in = rawHelloStream.data() + i;
        stream.avail_in = 1U;
        status = mz_inflate(&stream, MZ_NO_FLUSH);
        ASSERT_TRUE(status == MZ_OK || status == MZ_STREAM_END) << "status=" << status << " at byte " << i;
    }

    EXPECT_EQ(status, MZ_STREAM_END);
    EXPECT_EQ(stream.total_in, static_cast<mz_ulong>(rawHelloStream.size()));
    EXPECT_EQ(AsStringView(out.data(), stream.total_out), helloText);
    EXPECT_EQ(mz_inflateEnd(&stream), MZ_OK);
}

TEST(MinizTest, InflateZlibStreamWithSingleByteOutputBuffer)
{
    mz_stream stream{};
    ASSERT_EQ(mz_inflateInit(&stream), MZ_OK);
    stream.next_in = zlibHelloStream.data();
    stream.avail_in = static_cast<unsigned int>(zlibHelloStream.size());

    std::string out;
    int status = MZ_OK;
    while (status == MZ_OK)
    {
        unsigned char byte = 0;
        stream.next_out = &byte;
        stream.avail_out = 1U;
        status = mz_inflate(&stream, MZ_NO_FLUSH);
        ASSERT_TRUE(status == MZ_OK || status == MZ_STREAM_END) << "status=" << status << " out=" << out.size();
        if (stream.total_out > out.size())
        {
            out.push_back(static_cast<char>(byte));
        }
    }

    EXPECT_EQ(status, MZ_STREAM_END);
    EXPECT_EQ(std::string_view(out), helloText);
    EXPECT_EQ(mz_inflateEnd(&stream), MZ_OK);
}

TEST(MinizTest, InflateResetAllowsStreamReuse)
{
    std::vector<unsigned char> out(outputBufferSize, 0);

    mz_stream stream{};
    ASSERT_EQ(mz_inflateInit(&stream), MZ_OK);
    stream.next_in = zlibHelloStream.data();
    stream.avail_in = static_cast<unsigned int>(zlibHelloStream.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<unsigned int>(out.size());
    ASSERT_EQ(mz_inflate(&stream, MZ_FINISH), MZ_STREAM_END);

    ASSERT_EQ(mz_inflateReset(&stream), MZ_OK);
    EXPECT_EQ(stream.total_in, 0U);
    EXPECT_EQ(stream.total_out, 0U);

    stream.next_in = zlibHelloStream.data();
    stream.avail_in = static_cast<unsigned int>(zlibHelloStream.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<unsigned int>(out.size());
    EXPECT_EQ(mz_inflate(&stream, MZ_FINISH), MZ_STREAM_END);
    EXPECT_EQ(AsStringView(out.data(), stream.total_out), helloText);
    EXPECT_EQ(mz_inflateEnd(&stream), MZ_OK);
}

// -----------------------------------------------------------------------------
// Low-level tinfl decompression API
// -----------------------------------------------------------------------------

TEST(MinizTest, TinflDecompressToHeapZlibStream)
{
    size_t outLen = 0;
    void *pHeap = tinfl_decompress_mem_to_heap(zlibHelloStream.data(), zlibHelloStream.size(), &outLen,
                                               TINFL_FLAG_PARSE_ZLIB_HEADER);
    ASSERT_NE(pHeap, nullptr);

    EXPECT_EQ(AsStringView(static_cast<const unsigned char *>(pHeap), outLen), helloText);
    mz_free(pHeap);
}

TEST(MinizTest, TinflDecompressToHeapRawStream)
{
    size_t outLen = 0;
    void *pHeap = tinfl_decompress_mem_to_heap(rawHelloStream.data(), rawHelloStream.size(), &outLen, 0);
    ASSERT_NE(pHeap, nullptr);

    EXPECT_EQ(AsStringView(static_cast<const unsigned char *>(pHeap), outLen), helloText);
    mz_free(pHeap);
}

TEST(MinizTest, TinflDecompressToHeapFailsOnInvalidData)
{
    size_t outLen = 0;
    EXPECT_EQ(tinfl_decompress_mem_to_heap(reservedBlockHeader.data(), reservedBlockHeader.size(), &outLen, 0),
              nullptr);
    EXPECT_EQ(outLen, 0U);
}

TEST(MinizTest, TinflDecompressToMem)
{
    std::string rawOut(helloText.size(), '\0');
    EXPECT_EQ(
        tinfl_decompress_mem_to_mem(rawOut.data(), rawOut.size(), rawHelloStream.data(), rawHelloStream.size(), 0),
        helloText.size());
    EXPECT_EQ(std::string_view(rawOut), helloText);

    std::string zlibOut(helloText.size(), '\0');
    EXPECT_EQ(tinfl_decompress_mem_to_mem(zlibOut.data(), zlibOut.size(), zlibHelloStream.data(),
                                          zlibHelloStream.size(), TINFL_FLAG_PARSE_ZLIB_HEADER),
              helloText.size());
    EXPECT_EQ(std::string_view(zlibOut), helloText);
}

TEST(MinizTest, TinflDecompressToMemFailsWhenOutputBufferIsTooSmall)
{
    std::string out(helloText.size() - 1, '\0');
    EXPECT_EQ(tinfl_decompress_mem_to_mem(out.data(), out.size(), rawHelloStream.data(), rawHelloStream.size(), 0),
              TINFL_DECOMPRESS_MEM_TO_MEM_FAILED);
}

TEST(MinizTest, TinflDecompressToMemFailsOnInvalidData)
{
    std::string out(helloText.size(), '\0');
    EXPECT_EQ(
        tinfl_decompress_mem_to_mem(out.data(), out.size(), reservedBlockHeader.data(), reservedBlockHeader.size(), 0),
        TINFL_DECOMPRESS_MEM_TO_MEM_FAILED);
}

TEST(MinizTest, TinflDecompressToCallback)
{
    std::string out;
    size_t inSize = zlibHelloStream.size();

    EXPECT_EQ(tinfl_decompress_mem_to_callback(zlibHelloStream.data(), &inSize, CollectChunk, &out,
                                               TINFL_FLAG_PARSE_ZLIB_HEADER),
              1);
    EXPECT_EQ(std::string_view(out), helloText);
    EXPECT_EQ(inSize, zlibHelloStream.size());
}

TEST(MinizTest, TinflDecompressToCallbackStopsOnRejectedChunk)
{
    std::string out;
    size_t inSize = rawHelloStream.size();

    EXPECT_EQ(tinfl_decompress_mem_to_callback(rawHelloStream.data(), &inSize, RejectChunk, &out, 0), 0);
    EXPECT_TRUE(out.empty());
}

TEST(MinizTest, TinflDecompressesMultipleStoredBlocks)
{
    // The payload is one byte longer than a single stored block can hold, so it needs two blocks.
    constexpr size_t payloadSize = maxStoredBlockSize + 1;
    std::string payload(payloadSize, '\0');
    for (size_t i = 0; i < payload.size(); ++i)
    {
        payload.at(i) = static_cast<char>(i % payloadPatternModulus);
    }

    auto input = StoredBlock(std::string_view(payload).substr(0, maxStoredBlockSize), false);
    const auto tail = StoredBlock(std::string_view(payload).substr(maxStoredBlockSize), true);
    input.insert(input.end(), tail.cbegin(), tail.cend());

    size_t outLen = 0;
    void *pHeap = tinfl_decompress_mem_to_heap(input.data(), input.size(), &outLen, 0);
    ASSERT_NE(pHeap, nullptr);

    EXPECT_EQ(outLen, payload.size());
    EXPECT_EQ(std::memcmp(pHeap, payload.data(), payload.size()), 0);
    mz_free(pHeap);
}

// -----------------------------------------------------------------------------
// Error descriptions
// -----------------------------------------------------------------------------

TEST(MinizTest, ErrorDescriptionsMatchStatusCodes)
{
    EXPECT_STREQ(mz_error(MZ_OK), "");
    EXPECT_STREQ(mz_error(MZ_STREAM_END), "stream end");
    EXPECT_STREQ(mz_error(MZ_DATA_ERROR), "data error");
    EXPECT_STREQ(mz_error(MZ_BUF_ERROR), "buf error");
    EXPECT_STREQ(mz_error(MZ_PARAM_ERROR), "parameter error");

    // An unknown status code has no description.
    EXPECT_EQ(mz_error(1234), nullptr);
}
