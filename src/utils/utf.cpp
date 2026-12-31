// Copyright (c) 2018-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/utf.h"
#include <cstddef>

#ifdef _WIN32
#include <climits>
#include <stringapiset.h>
#else
#include <cerrno>
#include <cstdint>
#include <iconv.h>
#include <limits>
#endif

namespace DNCDbg
{

namespace
{

#ifdef FEATURE_PAL

// Result of IconvDescriptor::Convert().
enum class ConvResult : uint8_t
{
    Ok,      // All input was converted.
    NoSpace, // The output buffer is too small; the conversion can be resumed.
    Error    // The input is invalid or incomplete; the conversion is aborted.
};

// iconv_open() resolves and caches the conversion modules, so it is much more expensive than
// the conversion itself. The descriptor is created once per thread and reused afterwards.
// The conversion state is stored in the descriptor, so a descriptor cannot be shared
// between threads.
class IconvDescriptor
{
  public:

    IconvDescriptor(const char *pToCode, const char *pFromCode) noexcept
        : descriptor(iconv_open(pToCode, pFromCode))
    {
    }

    ~IconvDescriptor()
    {
        if (IsOpen())
        {
            iconv_close(descriptor);
        }
    }

    // Non-copyable, non-movable.
    IconvDescriptor(const IconvDescriptor &) = delete;
    IconvDescriptor(IconvDescriptor &&) = delete;
    IconvDescriptor &operator=(const IconvDescriptor &) = delete;
    IconvDescriptor &operator=(IconvDescriptor &&) = delete;

    [[nodiscard]] bool IsOpen() const
    {
        // iconv_open() returns (iconv_t)-1 on error; the check compares the integer value.
        return reinterpret_cast<intptr_t>(descriptor) != -1;
    }

    // Converts input from `pInBuf` (`inBytesLeft` bytes) into `pOutBuf` (`outBytesLeft` bytes).
    // On return, the pointers and counters point to the first unconsumed input and the first
    // free output byte, so the conversion can be resumed after ConvResult::NoSpace.
    [[nodiscard]] ConvResult Convert(const char *&pInBuf, size_t &inBytesLeft, char *&pOutBuf, size_t &outBytesLeft)
    {
        char *pInCursor = const_cast<char *>(pInBuf); // NOLINT(cppcoreguidelines-pro-type-const-cast)

        const size_t rc = iconv(descriptor, &pInCursor, &inBytesLeft, &pOutBuf, &outBytesLeft);
        pInBuf = pInCursor;

        if (rc == 0)
        {
            return ConvResult::Ok;
        }
        if (rc == static_cast<size_t>(-1) && errno == E2BIG)
        {
            return ConvResult::NoSpace;
        }

        // Any other result is a failure: the conversion returned (size_t)-1, or it reported an
        // irreversible conversion. The UTF-8 and UTF-16 conversions are lossless, so an irreversible
        // conversion means that invalid input was replaced instead of rejected.
        // Drop the state of the failed conversion, so the next call starts from the initial state.
        iconv(descriptor, nullptr, nullptr, nullptr, nullptr);
        return ConvResult::Error;
    }

  private:

    iconv_t descriptor;
};

std::u16string Utf8ToUtf16(const char *pUtf8Str, size_t utf8Len)
{
#if BIGENDIAN
    constexpr const char *pToCode = "UTF-16BE";
#else
    constexpr const char *pToCode = "UTF-16LE";
#endif
    // Convert from UTF-8 to UTF-16; the descriptor is opened once per thread.
    static thread_local IconvDescriptor conv(pToCode, "UTF-8");

    if (utf8Len == 0 || !conv.IsOpen())
    {
        return {};
    }

    // The check rejects sizes that would make the size arithmetic below overflow.
    if (utf8Len > (std::numeric_limits<size_t>::max)() / sizeof(char16_t))
    {
        return {};
    }

    // UTF-8 never needs more UTF-16 code units than input bytes: a 1-3 byte sequence gives one
    // code unit, and a 4-byte sequence gives two code units. So an upper bound is allocated
    // once, and the conversion never needs more space than that.
    std::u16string out(utf8Len, u'\0');
    char *pOutBuf = reinterpret_cast<char *>(out.data());
    size_t outBytesLeft = utf8Len * sizeof(char16_t);
    const char *pInBuf = pUtf8Str;
    size_t inBytesLeft = utf8Len;

    if (conv.Convert(pInBuf, inBytesLeft, pOutBuf, outBytesLeft) != ConvResult::Ok)
    {
        return {};
    }

    // Shrink in place: the buffer is not reallocated, no copy is made.
    out.resize((utf8Len * sizeof(char16_t) - outBytesLeft) / sizeof(char16_t));
    return out;
}

// The largest number of UTF-8 bytes produced by one UTF-16 code unit.
constexpr size_t maxUtf8BytesPerUtf16Unit = 3;

std::string Utf16ToUtf8(const char16_t *pUtf16Str, size_t utf16Len)
{
#if BIGENDIAN
    constexpr const char *pFromCode = "UTF-16BE";
#else
    constexpr const char *pFromCode = "UTF-16LE";
#endif
    // Convert from UTF-16 to UTF-8; the descriptor is opened once per thread.
    static thread_local IconvDescriptor conv("UTF-8", pFromCode);

    if (utf16Len == 0 || !conv.IsOpen())
    {
        return {};
    }

    // A UTF-16 code unit gives at most maxUtf8BytesPerUtf16Unit bytes of UTF-8.
    // A surrogate pair gives 4 bytes for 2 code units, which is within this limit.
    // The check rejects sizes that would make the size arithmetic below overflow.
    if (utf16Len > (std::numeric_limits<size_t>::max)() / maxUtf8BytesPerUtf16Unit)
    {
        return {};
    }

    // Most text is ASCII, where one UTF-16 code unit gives exactly one byte of UTF-8. The buffer
    // starts with that size and grows only when the conversion reports NoSpace, so typical data
    // does not reserve memory for the worst case.
    std::string out(utf16Len, '\0');
    const char *pInBuf = reinterpret_cast<const char *>(pUtf16Str);
    size_t inBytesLeft = utf16Len * sizeof(char16_t);
    size_t outUsed = 0;

    for (;;)
    {
        char *pOutBuf = out.data() + outUsed;
        size_t outBytesLeft = out.size() - outUsed;

        const ConvResult result = conv.Convert(pInBuf, inBytesLeft, pOutBuf, outBytesLeft);
        outUsed = static_cast<size_t>(pOutBuf - out.data());

        if (result == ConvResult::Ok)
        {
            break;
        }
        if (result == ConvResult::Error)
        {
            return {};
        }

        // Reserve the worst case for the remaining input, which is at most maxUtf8BytesPerUtf16Unit bytes per code
        // unit. The bytes already written are kept, and the conversion resumes where it stopped. Rounding up guarantees
        // room for at least one code unit, so the loop always makes progress.
        out.resize(outUsed + ((inBytesLeft + sizeof(char16_t) - 1) / sizeof(char16_t)) * maxUtf8BytesPerUtf16Unit);
    }

    // Shrink in place: the buffer is not reallocated, no copy is made.
    out.resize(outUsed);
    return out;
}

#endif // FEATURE_PAL

// Converts a UTF-16 string view to UTF-8. The view does not need to be null-terminated.
std::string Utf16ToUtf8(WSTRING_VIEW wstr)
{
    if (wstr.empty())
    {
        return {};
    }

#ifdef _WIN32
    if (wstr.size() > static_cast<size_t>(INT_MAX))
    {
        return {};
    }
    const int wstrUnits = static_cast<int>(wstr.size());

    // Ask for the required buffer size first, so the result is allocated exactly once.
    const int count = WideCharToMultiByte(CP_UTF8, 0, wstr.data(), wstrUnits, nullptr, 0, nullptr, nullptr);
    if (count <= 0)
    {
        return {};
    }

    std::string str(static_cast<size_t>(count), '\0');
    // The length is passed explicitly instead of -1, so the terminating null character is
    // not included in the result.
    if (WideCharToMultiByte(CP_UTF8, 0, wstr.data(), wstrUnits, str.data(), count, nullptr, nullptr) != count)
    {
        return {};
    }
    return str;
#else
    return Utf16ToUtf8(wstr.data(), wstr.size());
#endif
}

} // unnamed namespace

std::string ToUtf8(const WCHAR *pWstr)
{
    if (!pWstr)
    {
        return {};
    }
    // The view measures the null-terminated input in place; copying it into a temporary WSTRING is unnecessary.
    return Utf16ToUtf8(WSTRING_VIEW(pWstr));
}

void AssignUtf8Name(WSTRING_VIEW wstr, std::string &nameUtf8)
{
    // ASCII strings, which are the vast majority, are narrowed in place, so no temporary string is created.
    constexpr WCHAR maxAsciiChar = 0x7F;

    nameUtf8.resize(wstr.size());
    for (size_t i = 0; i < wstr.size(); ++i)
    {
        if (wstr.at(i) > maxAsciiChar)
        {
            nameUtf8 = Utf16ToUtf8(wstr);
            return;
        }
        nameUtf8.at(i) = static_cast<char>(wstr.at(i));
    }
}

WSTRING ToUtf16(std::string_view utf8)
{
#ifdef _WIN32
    if (utf8.empty() || utf8.size() > static_cast<size_t>(INT_MAX))
    {
        return {};
    }
    const int utf8Bytes = static_cast<int>(utf8.size());

    // Ask for the required buffer size first, so the result is allocated exactly once.
    const int count = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), utf8Bytes, nullptr, 0);
    if (count <= 0)
    {
        return {};
    }

    WSTRING wstr(static_cast<size_t>(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, utf8.data(), utf8Bytes, wstr.data(), count) != count)
    {
        return {};
    }
    return wstr;
#else
    // The UTF-8 data is passed as a pointer and a length, so no temporary copy is created.
    return Utf8ToUtf16(utf8.data(), utf8.size());
#endif
}

} // namespace DNCDbg
