// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_FUNCTION_REF_H
#define UTILS_FUNCTION_REF_H

#include <cstddef>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

namespace DNCDbg
{

// A non-owning reference to a callable with the signature R(Args...). Unlike std::function, it never allocates.
// The callable must outlive the FunctionRef that refers to it. Use it for callbacks that are only invoked
// during the call and never stored. Implicit construction lets lambdas and functions be passed directly,
// like std::function.
template <typename Signature>
class FunctionRef;

template <typename R, typename... Args>
class FunctionRef<R(Args...)>
{
  public:

    using FunctionPtr = R (*)(Args...);

    template <typename F, typename = std::enable_if_t<!std::is_same_v<F, FunctionRef> &&
                                                      !std::is_function_v<F> &&
                                                      !std::is_pointer_v<F> &&
                                                      !std::is_member_pointer_v<F> &&
                                                      std::is_invocable_r_v<R, const F &, Args...>>>
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
    FunctionRef(const F &callable) noexcept
        : m_pCallable(std::addressof(callable)),
          m_invoker(&InvokeObject<F>)
    {
    }

    // Plain functions have no object to point to, so the function pointer value itself is stored as a data pointer.
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
    FunctionRef(FunctionPtr pFunction) noexcept
        : m_pCallable(ToDataPointer(pFunction)),
          m_invoker(&InvokeFunction<FunctionPtr>)
    {
    }

    // The nullptr literal converts to FunctionPtr, but such a reference has no callable and could only fail when it
    // is called, so the conversion is rejected at compile time. A function pointer that holds nullptr is not rejected,
    // because its value is only known at run time.
    FunctionRef(std::nullptr_t) = delete;

    // Other function pointers that are invocable with Args... and whose result converts to R, for example
    // int(*)(int) for a FunctionRef<void(int)>. Like the callable constructor, they are accepted implicitly.
    template <typename Fn, typename = std::enable_if_t<!std::is_same_v<Fn, FunctionPtr> &&
                                                       std::is_pointer_v<Fn> &&
                                                       std::is_function_v<std::remove_pointer_t<Fn>> &&
                                                       std::is_invocable_r_v<R, Fn, Args...>>>
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
    FunctionRef(Fn pFunction) noexcept
        : m_pCallable(ToDataPointer(pFunction)),
          m_invoker(&InvokeFunction<Fn>)
    {
    }

    R operator()(Args... args) const
    {
        return m_invoker(*this, std::forward<Args>(args)...);
    }

  private:

    using Invoker = R (*)(const FunctionRef &, Args...);

    // For a void signature the callable's result (if any) is discarded, as with std::function. The cast marks the
    // discard as intentional, so a [[nodiscard]] result does not trigger a warning. The function pointer invoker
    // below discards the result in the same way.
    template <typename F>
    static R InvokeObject(const FunctionRef &self, Args... args)
    {
        if constexpr (std::is_void_v<R>)
        {
            static_cast<void>((*static_cast<const F *>(self.m_pCallable))(std::forward<Args>(args)...));
        }
        else
        {
            return (*static_cast<const F *>(self.m_pCallable))(std::forward<Args>(args)...);
        }
    }

    template <typename Fn>
    static R InvokeFunction(const FunctionRef &self, Args... args)
    {
        if constexpr (std::is_void_v<R>)
        {
            static_cast<void>(ToFunctionPtr<Fn>(self.m_pCallable)(std::forward<Args>(args)...));
        }
        else
        {
            return ToFunctionPtr<Fn>(self.m_pCallable)(std::forward<Args>(args)...);
        }
    }

    // Function pointers are converted through memcpy instead of reinterpret_cast, because conversion between
    // function pointers and object pointers is conditionally-supported in the standard.
    template <typename Fn>
    static const void *ToDataPointer(Fn pFunction) noexcept
    {
        static_assert(sizeof(Fn) == sizeof(const void *), "Function pointer size must match data pointer size");
        const void *pData = nullptr;
        std::memcpy(&pData, &pFunction, sizeof(pData));
        return pData;
    }

    template <typename Fn>
    static Fn ToFunctionPtr(const void *pData) noexcept
    {
        Fn pFunction = nullptr;
        std::memcpy(&pFunction, &pData, sizeof(pFunction));
        return pFunction;
    }

    // Holds either a pointer to the callable object or the function pointer value itself.
    // m_invoker determines how m_pCallable is interpreted, so no separate tag is needed.
    const void *m_pCallable;
    Invoker m_invoker;
};

} // namespace DNCDbg

#endif // UTILS_FUNCTION_REF_H
