// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_TORELEASE_H
#define UTILS_TORELEASE_H

#include <cassert>
#include <memory>

namespace DNCDbg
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
        : m_pObject(nullptr)
    {
    }

    explicit ToRelease(T *pObject)
        : m_pObject(pObject)
    {
    }

    ~ToRelease()
    {
        Free();
    }

    ToRelease &operator=(T *pObject)
    {
        // Assigning the pointer that is already held must not release the object: it is still owned here.
        if (m_pObject != pObject)
        {
            Free();
            m_pObject = pObject;
        }
        return *this;
    }

    T *operator->() const
    {
        assert(m_pObject != nullptr); // accessing nullptr pointer
        return m_pObject;
    }

    operator T *() const // NOLINT(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
    {
        return m_pObject;
    }

    T **operator&()
    {
        assert(m_pObject == nullptr); // make sure, that previously stored value of type `T' isn't lost
        return &m_pObject;
    }

    // Special case for CallFunction() arguments in order to avoid temporary array pointers creation code.
    // DO NOT use it, unless you know what you are doing. Operator & must be used instead.
    T **GetRef()
    {
        return &m_pObject;
    }

    [[nodiscard]] T *GetPtr() const
    {
        return m_pObject;
    }

    T *Detach()
    {
        T *pT = m_pObject;
        m_pObject = nullptr;
        return pT;
    }

    void Free()
    {
        if (m_pObject != nullptr)
        {
            m_pObject->Release();
            m_pObject = nullptr;
        }
    }

    ToRelease(ToRelease &&other) noexcept
        : m_pObject(other.m_pObject)
    {
        other.m_pObject = nullptr;
    }
    ToRelease &operator=(ToRelease &&other) noexcept
    {
        // Self-move must keep the object: releasing it here would leave a dangling pointer.
        // std::addressof is used because ToRelease overloads operator&.
        if (this != std::addressof(other))
        {
            if (m_pObject != nullptr)
            {
                m_pObject->Release();
            }

            m_pObject = other.m_pObject;
            other.m_pObject = nullptr;
        }
        return *this;
    }
    ToRelease(const ToRelease &) = delete;
    ToRelease &operator=(const ToRelease &) = delete;
    // A holder never takes over the pointer of a holder of another type: the interfaces are converted by
    // QueryInterface() only, which takes a reference of its own. Without these deletions, such a transfer would
    // assign the pointer through the conversion operator, which does not detach the source, so both holders would
    // keep the object and release it twice.
    template <class U>
    ToRelease(ToRelease<U> &&) = delete;
    template <class U>
    ToRelease &operator=(ToRelease<U> &&) = delete;
    template <class U>
    ToRelease(const ToRelease<U> &) = delete;
    template <class U>
    ToRelease &operator=(const ToRelease<U> &) = delete;

  private:

    T *m_pObject;
};

} // namespace DNCDbg

#endif // UTILS_TORELEASE_H
