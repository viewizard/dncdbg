// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_TORELEASE_H
#define UTILS_TORELEASE_H

#include <cassert>
#include <memory>

namespace dncdbg
{

// Based on diagnostics/src/SOS/Strike/util.h `ToRelease` class code.
// This class acts as a smart pointer which calls the Release method on any object
// you place in it when the ToRelease class falls out of scope.  You may use it
// just like you would a standard pointer to a COM object (including if (foo),
// if (!foo), if (foo == 0), etc) except for two caveats:
//     1. This class never calls AddRef and it always calls Release when it
//        goes out of scope.
//     2. You should never use & to try to get a pointer to a pointer unless
//        you call Release first, or you will leak whatever this object contains
//        prior to updating its internal pointer.
template <class T>
class ToRelease
{
  public:

    ToRelease()
        : m_ptr(nullptr)
    {
    }

    explicit ToRelease(T *ptr)
        : m_ptr(ptr)
    {
    }

    ~ToRelease()
    {
        Free();
    }

    ToRelease &operator=(T *ptr)
    {
        // Assigning the pointer that is already held must not release the object: it is still owned here.
        if (m_ptr != ptr)
        {
            Free();
            m_ptr = ptr;
        }
        return *this;
    }

    T *operator->() const
    {
        assert(m_ptr != nullptr); // accessing nullptr pointer
        return m_ptr;
    }

    operator T *() const // NOLINT(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
    {
        return m_ptr;
    }

    T **operator&()
    {
        assert(m_ptr == nullptr); // make sure, that previously stored value of type `T' isn't lost
        return &m_ptr;
    }

    // Special case for CallFunction() arguments in order to avoid temporary array pointers creation code.
    // DO NOT use it, unless you know what you are doing. Operator & must be used instead.
    T **GetRef()
    {
        return &m_ptr;
    }

    [[nodiscard]] T *GetPtr() const
    {
        return m_ptr;
    }

    T *Detach()
    {
        T *pT = m_ptr;
        m_ptr = nullptr;
        return pT;
    }

    void Free()
    {
        if (m_ptr != nullptr)
        {
            m_ptr->Release();
            m_ptr = nullptr;
        }
    }

    ToRelease(ToRelease &&other) noexcept
        : m_ptr(other.m_ptr)
    {
        other.m_ptr = nullptr;
    }
    ToRelease &operator=(ToRelease &&other) noexcept
    {
        // Self-move must keep the object: releasing it here would leave a dangling pointer.
        // std::addressof is used because ToRelease overloads operator&.
        if (this != std::addressof(other))
        {
            if (m_ptr != nullptr)
            {
                m_ptr->Release();
            }

            m_ptr = other.m_ptr;
            other.m_ptr = nullptr;
        }
        return *this;
    }
    ToRelease(const ToRelease &) = delete;
    ToRelease &operator=(const ToRelease &) = delete;

  private:

    T *m_ptr;
};

} // namespace dncdbg

#endif // UTILS_TORELEASE_H
