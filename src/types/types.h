// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef TYPES_TYPES_H
#define TYPES_TYPES_H

#ifdef FEATURE_PAL
#include <pal_mstypes.h>
#else
#include <wtypes.h>
#endif

#include <cassert>
#include <climits>
#include <cstdint>
#include <string>
#include <type_traits>
#include <unordered_set>

namespace DNCDbg
{

// This is a helper class that simplifies the creation of custom scalar types
// (ones that provide strong typing and disallow mixing with any other scalar types).
// Basically, these types support the equality comparison operators and operator<
// (to allow using such types with STL containers).
//
// The comparison operators use GetScalarValue() instead of the conversion operator, so values can be
// compared even when they are in the invalid state (the conversion operator asserts validity).

template <typename T>
struct CustomScalarType
{
    // The comparison operators with a plain scalar accept integral values only. A value of one custom scalar type
    // is never compared with a value of another one, because the comparison would mix the types that the template
    // exists to keep apart. A bool is excluded as well, because the custom scalar types convert to bool only as an
    // explicit validity check, not as a value.
    template <typename U>
    using EnableIfIntegralScalar = std::enable_if_t<std::is_integral_v<U> && !std::is_same_v<U, bool>>;

    friend bool operator==(T a, T b) noexcept
    {
        return ScalarEquals(a.GetScalarValue(), b.GetScalarValue());
    }
    template <typename U, typename = EnableIfIntegralScalar<U>>
    friend bool operator==(T a, U b) noexcept
    {
        return ScalarEquals(a.GetScalarValue(), b);
    }
    template <typename U, typename = EnableIfIntegralScalar<U>>
    friend bool operator==(U a, T b) noexcept
    {
        return ScalarEquals(a, b.GetScalarValue());
    }
    friend bool operator!=(T a, T b) noexcept
    {
        return !(a == b);
    }
    template <typename U, typename = EnableIfIntegralScalar<U>>
    friend bool operator!=(T a, U b) noexcept
    {
        return !(a == b);
    }
    template <typename U, typename = EnableIfIntegralScalar<U>>
    friend bool operator!=(U a, T b) noexcept
    {
        return !(a == b);
    }

    friend bool operator<(T a, T b) noexcept
    {
        return a.GetScalarValue() < b.GetScalarValue();
    }

  private:

    // Compares two integral values that can differ in signedness and width. The usual arithmetic conversions
    // would compare a negative signed value as a large unsigned one, so the sign is checked first and the
    // comparison itself is performed on values of one signedness. Such a comparison does not trigger the
    // signed/unsigned mismatch warning (C4389) either.
    template <typename A, typename B>
    [[nodiscard]] static constexpr bool ScalarEquals(A a, B b) noexcept
    {
        if constexpr (std::is_signed_v<A> == std::is_signed_v<B>)
        {
            return a == b;
        }
        else if constexpr (std::is_signed_v<A>)
        {
            return a >= 0 && static_cast<std::make_unsigned_t<A>>(a) == b;
        }
        else
        {
            return b >= 0 && a == static_cast<std::make_unsigned_t<B>>(b);
        }
    }

    CustomScalarType() = default;
    friend T;
};

// Data type that represents a thread ID.
class ThreadId : public CustomScalarType<ThreadId>
{
  public:

    using ScalarType = int;

    // The value used when ThreadId is not initialized or is unknown.
    static const ThreadId Invalid;

    // This should be used as the Any/All threads marker in the protocol (for Emit...Event).
    static const ThreadId AllThreads;

    ThreadId() noexcept
        : ThreadId(Invalid)
    {
    }

    explicit ThreadId(int threadId) noexcept
        : m_id(threadId)
    {
        assert(threadId != InvalidValue && threadId != AllThreadsValue);
    }

    explicit ThreadId(DWORD threadId) noexcept
        : ThreadId(static_cast<int>(threadId))
    {
    }

    explicit operator bool() const noexcept
    {
        return m_id != InvalidValue;
    }

    // Returns the underlying value without the validity check performed by the conversion operator.
    [[nodiscard]] ScalarType GetScalarValue() const noexcept
    {
        return m_id;
    }

    explicit operator ScalarType() const noexcept
    {
        return assert(*this), m_id;
    }

  private:

    enum SpecialValues // NOLINT(performance-enum-size,cppcoreguidelines-use-enum-class)
    {
        InvalidValue = 0,
        AllThreadsValue = -1
    };

    int m_id;

    constexpr explicit ThreadId(SpecialValues val) noexcept
        : m_id(val)
    {
    }
};

// Data type that represents the stack frame depth (level).
class FrameLevel : public CustomScalarType<FrameLevel>
{
  public:

    using ScalarType = int;

    static constexpr int maxFrameLevel = SHRT_MAX;

    FrameLevel() noexcept
        : m_level(-1)
    {
    }

    explicit FrameLevel(unsigned level) noexcept
        : m_level{(assert(level <= static_cast<unsigned>(maxFrameLevel)), static_cast<int>(level))}
    {
    }
    explicit FrameLevel(int level) noexcept
        : FrameLevel(static_cast<unsigned>(level))
    {
    }

    // Returns the underlying value without the validity check performed by the conversion operator.
    [[nodiscard]] ScalarType GetScalarValue() const noexcept
    {
        return m_level;
    }

    explicit operator ScalarType() const noexcept
    {
        return assert(*this), m_level;
    }
    explicit operator bool() const noexcept
    {
        return m_level != -1;
    }

  private:

    int m_level;
};

// Unique stack frame identifier that persists until the program is continued.
class FrameId : public CustomScalarType<FrameId>
{
  public:

    using ScalarType = int;

    static constexpr int32_t maxFrameId = INT32_MAX;

    FrameId() noexcept
        : m_id(-1)
    {
    }
    FrameId(ThreadId thread, FrameLevel level);
    explicit FrameId(int frameId) noexcept;

    // Returns the underlying value without the validity check performed by the conversion operator.
    [[nodiscard]] ScalarType GetScalarValue() const noexcept
    {
        return m_id;
    }

    explicit operator ScalarType() const noexcept
    {
        return assert(*this), m_id;
    }
    explicit operator bool() const noexcept
    {
        return m_id != -1;
    }

    [[nodiscard]] ThreadId GetThread() const noexcept;
    [[nodiscard]] FrameLevel GetLevel() const noexcept;

    static void Cleanup();

  private:

    ScalarType m_id;
};

enum class FormatSpecifier : uint16_t
{
    // clang-format off
    None                       = 0,
    ForceEvaluation            = 1U,
    DecimalInteger             = 1U << 1U,
    HexadecimalInteger         = 1U << 2U,
    Dynamic                    = 1U << 3U,
    EvaluatesWithNoSideEffects = 1U << 4U,
    StringWithNoQuotes         = 1U << 5U,
    DisplaysHiddenMembers      = 1U << 6U,
    DisplaysInRawMode          = 1U << 7U,
    Results                    = 1U << 8U,
    WalkContainerMembers       = 1U << 9U
    // clang-format on
};

constexpr FormatSpecifier operator|(FormatSpecifier lhs, FormatSpecifier rhs) noexcept
{
    using T = std::underlying_type_t<FormatSpecifier>;
    // Every enumerator is a single flag bit (None is zero), so a combination of flags is intentionally a value of
    // the enum that has no enumerator of its own.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    return static_cast<FormatSpecifier>(static_cast<T>(lhs) | static_cast<T>(rhs));
}

constexpr FormatSpecifier operator&(FormatSpecifier lhs, FormatSpecifier rhs) noexcept
{
    using T = std::underlying_type_t<FormatSpecifier>;
    // The operands are flag combinations, so the result is a combination of flags as well.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    return static_cast<FormatSpecifier>(static_cast<T>(lhs) & static_cast<T>(rhs));
}

enum class StepType : uint8_t
{
    StepIn,
    StepOver,
    StepOut
};

enum class ValueKind : uint8_t
{
    Scope,
    Static,
    Variable
};

enum class HitConditionOp : uint8_t
{
    None,           // hit condition not set
    Less,           // <N
    LessOrEqual,    // <=N
    Equal,          // ==N
    Greater,        // >N
    GreaterOrEqual, // N or >=N
    EveryN          // %N
};

struct HitCondition
{
    HitConditionOp op{HitConditionOp::None};
    uint32_t n{0};

    constexpr bool operator==(const HitCondition &other) const noexcept
    {
        return op == other.op && n == other.n;
    }

    constexpr bool operator!=(const HitCondition &other) const noexcept
    {
        return !(*this == other);
    }
};

} // namespace DNCDbg

#endif // TYPES_TYPES_H
