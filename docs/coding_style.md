# C++ Coding Style

This document describes the C++ coding style used by the DNCDbg project. The formatting rules are enforced by [`.clang-format`](../.clang-format) at the repository root, and static-analysis checks are configured in [`.clang-tidy`](../.clang-tidy).

The style is based on the LLVM style with the adjustments listed below.

## Applying the formatter

Format a single file:

```sh
clang-format -i path/to/file.cpp
```

Format only the lines you have changed (recommended before committing):

```sh
git clang-format
```

Use a recent `clang-format` release, because older versions may not recognize every option in the configuration. Different versions may format a few edge cases differently.

Do not reformat code unrelated to your change.

## File layout

- Every source file starts with the copyright and license header. Files inherited from NetCoreDbg keep the original Samsung copyright line above the project line:

  ```c++
  // Copyright (c) 2027 Mikhail Kurinnoi
  // Distributed under the MIT License.
  // See the LICENSE file in the project root for more information.
  ```

- Headers use `#ifndef`/`#define`/`#endif` include guards, and the closing `#endif` carries the guard name:

  ```c++
  #ifndef UTILS_MEMORYBUFFER_H
  #define UTILS_MEMORYBUFFER_H

  // ...

  #endif // UTILS_MEMORYBUFFER_H
  ```

- File names use `snake_case` (for example `remote_console.cpp`, `dap_events.h`).

- Includes are ordered in two groups, each sorted alphabetically (case-sensitive):
  1. Project headers, quoted (`#include "utils/logger.h"`).
  2. Standard and system headers, in angle brackets (`<cstdint>`, `<string>`, `<gsl/span>`, ...).

  Example (`src/utils/downloader_unix.cpp`):

  ```c++
  #include "config/config.h"
  #include "utils/downloader.h"
  #include "utils/int_to_string.h"
  #include <array>
  #include <curl/curl.h>
  #include <dlfcn.h>
  ```

  A blank line may separate include blocks; mandatory platform prologue headers (for example `<cor.h>`/`<cordebug.h>`, and `<specstrings_undef.h>` after them) may form such a leading block before the related header.

  The file's own header (for example `main.h` in `src/main.cpp`) is always the first include.

  Headers under `src/` are included relative to `src/` (`#include "utils/logger.h"`), and headers under `unit-tests/` are included relative to the project root (`#include "unit-tests/utils/filesystem_test_util.h"`).

## Indentation

- Use **four spaces** per indentation level.
- **Never** use tabs.
- Namespace contents are not indented.
- `switch`/`case` labels are indented one level inside the `switch`.

## Braces

Use the [Allman style](https://en.wikipedia.org/wiki/Indentation_style#Allman_style): the opening brace is always placed on its own line.

```c++
void MemoryBuffer::Flush()
{
    if (m_pMappedData == nullptr)
    {
        return;
    }
}
```

- Always use braces for the body of a control statement, even for a single statement.
- `else`/`else if` and `while` (of a `do`-`while` loop) start on a new line.
- The body of a lambda stays on the same line as its capture list when the lambda is short:

  ```c++
  return std::find_if(m_data.cbegin(), m_data.cend(),
                      [&](const ValueType &other) { return other.second == val; });
  ```

## Line length

The maximum line length is **120 characters**.

Long string literals or other tokens that cannot be split are the only exceptions.

## Whitespace

- Do not use spurious spaces. For example, write `if (someVar == 0)`, not `if ( someVar == 0 )`.
- Use a single space after a comma, around binary operators, and around `=`.
- Do not leave trailing whitespace at the end of a line.

The formatter normalizes the whitespace; do not fight it by hand.

## Empty lines

- Never use more than one consecutive empty line. For example, do not put two blank lines between members of a type.
- Put a blank line **after** every `public:`, `private:` and `protected:` access modifier.
- Put a blank line **before** an access modifier, unless it directly follows the opening `{` of the class or struct.

```c++
class MemoryBuffer
{
  public:

    MemoryBuffer() = default;

  private:

    void Release() noexcept;

    size_t m_fileSize = 0;
};
```

## Pointers and references

The `*` and `&` bind to the name, not to the type:

```c++
ICorDebugThread *pThread;
const std::string &filePath;
```

## Naming conventions

| Entity | Convention | Examples |
| --- | --- | --- |
| Local variables, parameters | `camelCase` | `fileSize`, `value`, `output` |
| Lambda parameters and captures | `camelCase` | `[&](const ValueType &other)` |
| Functions and methods | `PascalCase` | `Open()`, `GetPtr()`, `ParseEnvNumber()` |
| Types (`class`, `struct`, `enum`, `enum class`, aliases) | `PascalCase` | `MemoryBuffer`, `StreamType` |
| Enumerators | `PascalCase` | `Stdout`, `Skipped`, `Ok` |
| Member variables | `m_` + `camelCase` | `m_fileSize`, `m_pMappedData` |
| Pointer variables and parameters | `p` + `PascalCase` | `pThread`, `pModule`, `pInputValue` |
| Pointer-to-pointer variables and parameters | `pp` + `PascalCase` | `ppInterface`, `ppResultValue` |
| `ToRelease<T>` variables and parameters | `tr` + `PascalCase` | `trModule`, `trFunction`, `trBreakpoint` |
| Constants (`constexpr`, file-scope `const`) | `camelCase` | `maxFileSize`, `readBufferSize` |
| Macros | `UPPER_SNAKE_CASE` | `LOGE`, `DNCDBG_*` |
| Namespaces | `PascalCase` | `DNCDbg::Config`, `DNCDbg::EvalStackMachine`, `DNCDbg::BuildInfo` |
| Files | `snake_case` | `remote_console.cpp`, `dap_events.h` |

Notes:

- Namespace names are `PascalCase`. The only exception is the project's root namespace `DNCDbg`, which keeps the uppercase `DNCDbg` spelling rather than a `PascalCase` form.
- The `p`, `pp` and `tr` prefixes are followed by a `PascalCase` noun, because they describe the pointed-to object, not the variable itself.
- Pointer, pointer-to-pointer and `ToRelease` **members** also take the `m_` prefix, placed in front of the `p`, `pp` or `tr` prefix (for example `m_pData`, `m_ppData`, `m_trValue`).
- The `tr` prefix is used for any `ToRelease<T>` object, whether it is a local variable, a parameter or a data member:

  ```c++
  ToRelease<ICorDebugModule> trModule;
  IfFailRet(pFrame->GetModule(&trModule));
  ```

- Boolean values need no special prefix; name them after the predicate, for example `isOpen`, `valid`, `editable`.

## Integer types

Use the fixed-size integer types from `<cstdint>`:

```c++
int8_t, uint8_t, int16_t, uint16_t, int32_t, uint32_t, int64_t, uint64_t
```

- Use unqualified fixed-size integer types only.
- Use `size_t` (unqualified, not `std::size_t`) for object sizes and counts, and `intptr_t`/`uintptr_t` for pointer-sized values.
- Use `bool` for booleans.
- Avoid the plain `int`, `unsigned`, `long` and `short` types for quantities.
- The plain types (and platform types such as `DWORD` or `HRESULT`) are only acceptable when required by a system, platform or COM API signature, or for `main(int argc, char **argv)` and raw byte buffers (`char`).
- For the limited MS type set allowed in MS API-related code, and for the not-allowed MS types and their replacements, see [types_usage.md](types_usage.md).

## Numeric literal suffixes

Use uppercase letters for numeric literal suffixes:

```c++
0U, 1U, 1024UL, 1000000ULL, 0xFFFFFFFFU, 1.0F
```

Do not use lowercase suffixes such as `0u`, `1ul`, `1000000ull` or `1.0f`. This applies to all suffix combinations, including `U`, `L`, `UL`, `LL`, `ULL` and `F`.

## Rationale for common cases

- Prefer `const` for values that are not modified, and pass read-only objects by `const` reference.
- Prefer constant iterators: use `cbegin()`/`cend()` instead of `begin()`/`end()` (for example `std::find_if(m_data.cbegin(), m_data.cend(), ...)`) and `crbegin()`/`crend()` instead of `rbegin()`/`rend()`, unless the iterator is used to modify the container or to move its elements.
- Define namespace-scope constants in headers as `inline constexpr`, not `constexpr`.
- Use `static constexpr` for `class`/`struct` members and plain `constexpr` inside functions (except lambda capture workarounds like MSVC C3493 or expression did not evaluate to a constant workarounds like MSVC C2131).
- Mark functions `noexcept` when they cannot throw, and `[[nodiscard]]` when their result must not be ignored, as done in the existing code.
- Do not wrap an ignored result in `static_cast<void>(...)` unless a diagnostic requires it. Discarding a return value is legal C++, so the cast is only needed for `[[nodiscard]]` calls and for the `cert-err33-c` clang-tidy functions (for example `signal()`); a plain `foo();` statement is enough otherwise.
- Keep functions short and focused; prefer early returns over deeply nested blocks.
- Leave unused parameters unnamed, and put their names in a comment, for example `void OnSignal(int /*signalNumber*/)`. Do not use `[[maybe_unused]]` for this purpose unless the parameter is needed on some platforms but not on others.
