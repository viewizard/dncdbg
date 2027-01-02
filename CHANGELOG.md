## [Unreleased]
Upcoming changes compared to the previous version.

#### Fixed
- Fixed the Linux and macOS transport opening a descriptor for an empty endpoint path; the path is now rejected with `E_FAIL` before any descriptor is created.
- Fixed the macOS zero `DNCDBG_HTTP_REQUEST_TIMEOUT` value falling back to the NSURLSession default; zero now disables the request timeout, as on other platforms.
- Fixed the libcurl implementation following endless redirect loops until the request timeout expires; the redirect count is now limited, as on other platforms.
- Fixed `DLOpen()` and `DLClose()` passing a null loader error message to the output streams when the loader reports no message.
- Fixed `DLOpen()` loading the main program on macOS and Linux for a null path; a null path now fails on every platform.
- Fixed `DLOpen()` loading the main program on Linux for an empty path; an empty path now fails on every platform.
- Fixed `DLSym()` passing a null handle or symbol name to the loader; a null handle or symbol name now returns `nullptr`.
- Fixed `DLClose()` passing a null handle to the loader on Windows; a null handle now returns `false`.
- Fixed `RemoveExtension()` returning `..` for a file name that consists of dots only, such as `...`.
- Fixed the Linux build failing on the narrowing conversion of the `readlink()` result in `GetExeAbsPath()`.
- Fixed `FunctionRef` with a `void` signature triggering a `[[nodiscard]]` warning when it discards the callable's result; the discard is now explicit.
- Fixed `FunctionRef` accepting a `nullptr` literal, which created a reference without a callable to invoke.
- Fixed the debuggee process inheriting duplicates of the input/output redirection pipes: on Unix-like systems it now inherits the standard descriptors only, and on Windows the pipe ends only through its standard handles.

<br>
<br>

## Version 1.4.3

#### Changed
- Updated tree-sitter-c-sharp version to 0.25.2.
- Removed the debug-only breakpoint count assertion of the module load callback; the breakpoint reload behavior is now covered by unit tests.
- Removed the debug-only reverse method range ordering of `FillMethodRanges()`; the nested level sorting is now covered by unit tests regardless of the input order.
- Removed the debug-only internal tests define; an unexpected value size now fails the evaluation of the boolean and `$pid`/`$tid` values with `E_FAIL`.
- Restricted the comparison of the custom scalar types to integral values; a comparison with a `bool` or a floating-point value no longer compiles.

#### Fixed
- Fixed the stack trace of a rethrown exception reporting an empty source checksum for a PDB source file without a hash.
- Fixed `Continue()` leaving the stop event flag cleared when resuming the process fails, so `IsRunning()` no longer reports a stopped debuggee as running.
- Fixed `Pause()` clearing the stop event flag when the thread ID is unknown and resuming fails, so a stopped debuggee was reported as running.
- Fixed `Goto::GetTarget()` dropping the reason of a method without executable code when a later method reports none, and reporting that reason when targets resolve.
- Fixed the launch command line dropping an empty argument: the debuggee process now receives an empty argument as `""`.
- Fixed the `DOTNET_DiagnosticPorts` value normalization keeping an empty port spec for a leading or repeated `;`; empty port specs are now skipped.
- Fixed the thread name lookup dereferencing a null managed thread object or a null `_name` field value; such a thread keeps the default `<No name>` name.
- Fixed printing a string value that holds a null character: the text after the null character is no longer dropped.
- Fixed the `setVariable` and `setExpression` requests dereferencing a null value that the debugger cannot obtain; the assignment now fails with an error.
- Fixed the `Static members` entry of a variable missing when its static members come after the first page of the members.
- Fixed the entry point token lookup treating an unknown optional header format as PE32+; a module file with such a header is now rejected.
- Fixed the assert failure in the exception callback for an exception thrown outside user code and caught in user code.
- Fixed the exception breakpoint hash treating exception type conditions and wildcard conditions with the same exception types as the same breakpoint.
- Fixed the breakpoint changed event of a function breakpoint being dropped when a failed resolution left some locations resolved.
- Fixed the condition error message of a function breakpoint doubling the parentheses of the parameter list filter, which reported `((int))` instead of `(int)`.
- Fixed the breakpoint changed event of a function breakpoint reporting only the condition when both the condition and the hit condition changed.
- Fixed a source breakpoint request that repeats a location, which duplicated the breakpoint and triggered an assert on the next request.
- Fixed a source breakpoint reported as verified when the activation of a later resolved location failed; the breakpoint is now unverified.
- Fixed the source breakpoints layer keeping an empty file entry after removing the last breakpoint of the file.
- Fixed the breakpoint helpers dereferencing a null breakpoint output pointer; the activation of a managed breakpoint now fails with `E_INVALIDARG`.
- Fixed the async stepper dereferencing a null async ID value; the async step now continues when the builder property getter reports no result.
- Fixed a class constant whose type no loaded module declares being reported as a null value; the literal value creation now fails.
- Fixed the literal local constant creation reading a truncated `System.Decimal` value past its end; the creation now reports `E_INVALIDARG`.
- Fixed the type lookup after a failed `this.<member>` lookup starting from the identifier after `this`, which could resolve a wrong name.
- Fixed `EvalWaiter` completing a later eval of a thread with the result of a dropped eval that the runtime reported late.
- Fixed a hang building the parameter list of a real code method name for an instance method whose frame reports no arguments.
- Fixed splitting a `DebuggerDisplayAttribute` or logpoint message into expression parts when an expression contains a brace in a string or character literal.
- Fixed the type proxy helpers calling the proxy constructor before reading the module addresses; a failed address query now fails without calling the constructor.
- Fixed the value helpers unboxing a box without an object value, reporting partial `System.Nullable<T>` fields, misreading non-canonical `hasValue` bytes, and keeping a stale array element.
- Fixed the integer remainder of `int.MinValue` or `long.MinValue` by -1 returning zero instead of reporting an overflow error, as C# does.
- Fixed undefined behavior in the floating-point division evaluation: a zero divisor now yields an infinity or a NaN, the same way as C# does.
- Fixed a bool value of the debuggee with a non-canonical byte being read as false; any non-zero byte is now true.
- Fixed the method invocation resolving the call target against an imported type whose display name could not be resolved; such imports are now skipped.
- Fixed the method invocation leaking the reference to the type reported by the method lookup when the lookup stops at the input type.
- Fixed `ToRelease` taking over the pointer of a holder of another type without detaching the source; such conversions are now rejected.
- Fixed the conditional access member binding dropping the generic type arguments of the member, so a generic method call now passes them.
- Fixed the conditional access member binding leaking a reference to the object value that the stack entry already holds.
- Fixed the extension method lookup missing the extension methods declared on `object` for a value of a type other than `object`.
- Fixed `WalkIndexers()` dereferencing a null signature pointer; a property whose getter is missing or has no signature is now skipped.
- Fixed the member walk dereferencing a null `RootHidden` member value and misreading a partially read class initialization flag.
- Fixed `WalkMethods()` dereferencing a null signature pointer; a method whose signature is missing or empty is now skipped.
- Fixed the local constant resolution relying on the platform's empty vector data pointer; an empty constant signature now fails explicitly with `E_POINTER`.
- Fixed the signature parser casting an out-of-range element type byte to `CorElementType`, which is undefined behavior; such a byte is now rejected with `E_INVALIDARG`.
- Fixed a negative `DNCDBG_*` environment variable value being accepted as a large unsigned value; the sign is now rejected as a parse failure.

<br>
<br>

## Version 1.4.2

#### Changed
- Updated tree-sitter-c-sharp version to 0.25.1.
- Changed the protocol log API: `SetupProtocolLogging()` is renamed to `OpenProtocolLog()`, which replaces a previously opened log, and the new `CloseProtocolLog()` flushes and closes the log file. Log file operations are now guarded by the output mutex.

#### Fixed
- Fixed `DbgShim` calling the OS library loader for an empty library path; an empty path is now rejected with `std::invalid_argument`.
- Fixed Windows `DownloadSource()` not enforcing the request timeout while waiting for the response.
- Fixed `DLClose()` crashing on Linux for a null handle; a null handle is now reported as a failure on every platform.
- Fixed the macOS process exit watcher (`kqueue`): the wait is retried when interrupted by a signal, `Cleanup()` no longer terminates the process when it is invoked from the exit callback, the still running process is not reported as exited when the exit event was not observed, and `kevent()` failures are logged with a thread-safe message.
- Fixed the Linux process exit watcher (`waitpid` hook): the exit of the tracked process is now reported when the process is reaped by a `waitpid()` call for any child (`pid` is 0, -1 or a negative process group ID), not only by a call for the tracked PID itself.
- Fixed `MemoryBuffer::Release()` not clearing the file size when no view is mapped.
- Fixed `USleep()`: on macOS and Linux the sleep now resumes for the remaining time when interrupted by a signal; on Windows a long duration no longer overflows the waitable timer due time, and the implementation falls back to `Sleep()` when the waitable timer cannot be created.
- Fixed `TerminateChildProcess()`: on Windows an already-exited process is no longer passed to `TerminateProcess()` and keeps its exit code; on macOS and Linux `kill()` failures are now logged with the saved `errno` and a thread-safe message.
- Fixed `PrintFloat()` and `PrintDouble()` keeping trailing zeros in the mantissa when a value switches to scientific notation (e.g. `1.234560000E+09` instead of `1.23456E+09`).
- Fixed `RemoteServer` reusing stream state from a previous session after `Close()`: buffered data and the stream state (such as EOF) are now reset by `Initialize()`.
- Fixed macOS `ToUtf16()` returning `?` for a UTF-8 sequence that encodes a code point above U+10FFFF: the system `iconv()` accepts such input as an irreversible conversion instead of rejecting it, which is now reported as a failure.
- Fixed `sourceFileMap` handling: a mapping location with a trailing delimiter (for example `C:\` or `C:\Dir1\`) now matches paths, and a new location with a trailing delimiter no longer produces a doubled delimiter in the mapped path.
- Fixed the expression parser rejecting comments at the beginning or at the end of an expression, such as `/*c*/ a + b` or `a + b /*c*/`, by unwrapping the generated wrapper statement.
- Fixed the expression parser rejecting a trailing line comment, such as `a + b // c`, by moving the semicolon and the closing braces to a new line so the comment cannot swallow them.
- Fixed `md_get_column_value_as_range()` in the vendored `dnmd` library reporting a wrapped row count when the next row of a list starts before the current row; the call now fails instead.
- Fixed the debuggee continue aborting with `CORDBG_E_BAD_THREAD_STATE` on an already-exited thread; such threads are now skipped unless they are the single-thread continue target.
- Fixed `std::out_of_range` on unknown bare names (e.g. `missingName == 1`); type lookup no longer uses an empty path or an empty identifier list.
- Fixed command-line option handling depending on the option order: all options are now validated before `--help`, `--version` or `--buildinfo` is acted on, and `--log`/`--loglevel` are applied only after parsing succeeds (so a failed parse no longer creates a log file).
- Fixed `--server` not resetting the protocol server port to the default port 4711 when it follows `--server=port`.
- Fixed the `KnownFrames` key generator (`IndexedStorage::NextId()`) wrapping to the wrong key on unsigned overflow; wrapping now uses the full `0..Max` range.
- Fixed `Config::Initialize()` keeping the value read by a previous call for an environment variable that is no longer set; the setting now falls back to its default value.
- Fixed the `attach` and `restart` requests passing a negative `processId` option to the debugger as a huge unsigned process identifier; a negative value is now rejected with `E_INVALIDARG`.
- Fixed the `setVariable` request reporting an empty `message` field in the failed response when the debugger provides no error text.
- Fixed the `writeMemory` request reporting a missing or non-string `data` option as a failure with the raw JSON library error text; the option is now validated like the other request options.
- Fixed a DAP request with a zero-length body forcing a debug session disconnect; it is now answered with a failed response.
- Fixed the DAP protocol loop waiting for another request after the `disconnect` command; the loop now stops as soon as `disconnect` completes.
- Fixed the type of an unsuffixed base-10 integer literal above `int.MaxValue`: it is now `uint` instead of `long`, and a literal above `long.MaxValue` is now `ulong` instead of a conversion error, as the C# rules for integer literal types require.
- Fixed a comma being accepted as the decimal point of a `System.Decimal` literal; a comma is now reported as an invalid character, as in C#.
- Fixed the async info cache reporting the initial and the cleaned state as a successful lookup of the nil module address and method token; the default lookup result is now an error.
- Fixed `PDBReader::GetSourceFile()` reporting the first document for a document index outside of the Document table; the call now fails.
- Fixed `PDBReader::GetMethodsRanges()`, `PDBReader::GetSequencePointByILOffset()`, `PDBReader::ResolveBreakpoints()`, `PDBReader::GetGotoTarget()` and `PDBReader::GetBreakpointLocations()` reporting a document index `0xFFFFFFFF` for a method without a document; the method is now skipped or the call returns an error.
- Fixed `PDBReader::ResolveBreakpoints()` reporting a line 0 breakpoint for a method with no sequence point at or after the requested position; it is now skipped.
- Fixed `PDBReader::GetGotoTarget()` reporting no executable code for a column before a multi-line sequence point start; the closest sequence point is now reported.
- Fixed the source reference layer registering a source twice for duplicate `EmbeddedSource` records or a repeated module load; stale references stayed resolvable after unload.
- Fixed the display name of a method in a nested generic type: the generic parameters of all enclosing types are now included, so the method shows the arguments of every enclosing generic type, not only of the declaring type.
- Fixed `ConvertDisplayToMetadataName()` returning an incomplete generic argument list for a malformed name with a `>` before the first `<`; the rest of the name from the first `<` is now processed.
- Fixed `SplitFQDisplayTypeName()` keeping top-level array brackets in the identifier name when no rank collector is given; the brackets are now dropped in that case as well.
- Fixed `GetGenericArgs()` ignoring a failure to resolve a generic argument type; the failure is now returned to the caller, and the arguments resolved before the failure are kept.
- Fixed `DisableJMCByAttributes()` reporting success when the method enumeration of a type failed; the enumeration failure is now returned to the caller.
- Fixed `ReadName()` repeating a failed metadata name read and passing a null `pNeeded` to the heap read, so the length reported by the heap read was ignored; the name is now clamped to the heap buffer size.
- Fixed `LoadModuleMetadata()` reporting a module compiled with optimizations enabled (`CORDEBUG_JIT_DEFAULT`) as not optimized.
- Fixed `ForEachModule()` ignoring assembly enumeration failures and returning the last callback status instead of `S_OK` when the walk completes.
- Fixed signature parsing appending array suffixes innermost-first, so nested array types now use C# order, for example `int[][,]` instead of `int[,][]`.
- Fixed calling convention checks in field and method signature parsing: field signatures require exactly `FIELD`, and vararg methods are detected by the low nibble.
- Fixed `ApplyGenericTypeParameters()` losing array suffixes of generic parameters, so `T[]` now keeps its array type after replacement (for example `string[][]`).
- Fixed `ParseMethodSig()` leaving the generic parameter count output unchanged for non-generic methods; it is now reset to zero before parsing.

<br>
<br>

## Version 1.4.1

#### Added
- Added trimmed [googletest](https://github.com/google/googletest) sources v1.18.0.
- Added the `DNCDBG_DAP_REQUEST_BODY_LIMIT` environment variable to limit the DAP request body size in bytes (50 MB by default; zero disables).
- Added the value 2 to the `DNCDBG_PDB_LOAD_POLICY` environment variable: all PDB data is loaded into memory instead of memory-mapping the PDB file.

#### Changed
- Renamed the `DNCDBG_PDB_MMAP_POLICY` environment variable to `DNCDBG_PDB_LOAD_POLICY`.
- Updated tree-sitter version to 0.27.3.
- Updated tree-sitter-c-sharp version to 0.25.0.
- Changed Diagnostic IPC timeouts from 30 seconds to 2 seconds.
- Changed identifier resolution to collect imports and aliases only for type lookups, reducing allocations and debugger calls.
- Changed `EvalWaiter` to use a condition variable instead of `std::promise`/`std::future`, removing heap allocations from every evaluation.
- Changed `ParseFormatSpecifier()` to binary-search a sorted constexpr table instead of a hash map, reducing allocations.
- Changed metadata name reads to use a stack buffer, removing heap allocations for field, type and method names.
- Changed the `SystemTypes` cache to use fixed-size constexpr tables, removing heap allocations, hashing and dynamic initialization.
- Changed the `EvalTextHelpers` text-with-eval helpers to reuse buffers and reserve output upfront, removing intermediate allocations.
- Changed the `TypeProxy` helpers to use a single cache and reusable buffers, removing per-type lookups and allocations.
- Changed `GetNullableValue()` to stop the field walk once both fields are found, removing a metadata call and allocation.
- Changed `IsEnumeration()` to reject element types other than class and value types before any debugger or metadata calls.
- Changed binary and unary operator evaluation to dispatch through a `switch`, build errors without `std::ostringstream`, and store unary results in place, removing allocations.
- Changed `ImplicitCast()` and `ForceCastToUint()` to skip redundant debugger reads and the primitive type hash set lookup.
- Changed `IsPrimitiveType()` to use a `switch`, and `GetPrimitiveData()` and `CreateICorValue()` to skip unneeded lookups and debugger calls.
- Changed element access evaluation to fill array indexes in place instead of by quadratic insertion.
- Changed method invocation evaluation to avoid heap allocations when boxing small values and fetch imports on demand.
- Changed object creation evaluation to fetch generic type arguments in one enumeration call and to avoid temporary error strings.
- Changed literal evaluation to avoid per-literal allocations and to dispatch predefined types through a `switch`.
- Changed generic name evaluation to build type names in one pass, reducing allocations.
- Changed string concatenation and coalesce evaluation to reuse buffers and stack entries, avoiding temporary allocations.
- Changed `BinaryOperator()` to read string operands only for `+`, `==` and `!=`, skipping debugger reads for other operators.
- Changed `GetFrontStackEntryValue()` to append the identifiers after each import name in a reserved list instead of inserting them at the front.
- Changed `ReplaceInternalNames()` and `Run()` to skip the substring scans and expression copies when no internal names are present.
- Changed `CallCastOperator()` to accept `std::string_view` names and to compare method signatures before names.
- Changed `Run()` to dispatch through a compile-time table of function pointers, removing hashing, allocations and dynamic initialization.
- Changed `Run()` to release each executed opcode immediately, reducing the peak memory of long expressions.
- Changed `CopyValue()` to copy values up to 16 bytes through a stack buffer, removing a heap allocation for each such copy.
- Changed `EvaluateExpression()` to collect property setter data only when the caller needs it and to move the real display type name to the caller, avoiding setter lookups, allocations and copies.
- Changed extension method type name matching to use a sorted vector instead of `std::unordered_set`, removing node allocations and hashing.
- Changed `WalkExtensionMethods()` to parse the `this` parameter of extension methods at module load, skipping non-matching methods without a signature parse.
- Changed `WalkGeneratedClassFields()` to read field names with a stack buffer in one metadata call.
- Changed `WalkGeneratedClassFields()` to enumerate display class fields in batches, removing per-frame field vector allocations.
- Changed `WalkGeneratedClassFields()` and `WalkStackVars()` to classify synthesized names first, skipping generated-name scans for normal fields and locals.
- Changed `WalkIndexers()` and `WalkMethods()` to reuse signature buffers across properties, methods and base types, removing per-member vector allocations.
- Changed `WalkMembers()` and `WalkStaticMembers()` to use `std::deque` walk queues and check browsable attributes after cheaper filters, removing per-element node allocations and skipping filtered members' lookups.
- Changed `WalkMembers()` to resolve metadata type names only for value types, skipping lookups for classes and arrays.
- Changed `WalkMethods()` to convert ASCII method names in place, removing heap allocations for long method names.
- Changed `WalkStackVars()` to read names with a stack buffer and convert ASCII names in place, removing allocations.
- Changed `WalkStackVars()` to parse the method signature at most once for unavailable arguments, including after a failed parse, removing repeated parsing and allocations.
- Changed `WalkStackVars()` to reserve its used-name set and release value enumerators early, reducing allocations and memory.
- Changed sanitizer builds to abort execution on the first ASan/UBSan error instead of continuing after printing a diagnostic.

#### Fixed
- Fixed the DAP request header being read without a size limit: a header longer than the `Content-Length` field with a 10-digit length and the `\r\n\r\n` delimiter (30 bytes) is now rejected with a `stderr` output event and closes the debug session.
- Fixed Windows `--server` hang when closing while waiting for client input.
- Fixed Windows debugger ports being shared with other processes by using exclusive socket binding.
- Fixed Windows remote console hang when closing while a client is connected and idle.
- Fixed log messages inheriting stream formatting, such as `std::hex` or `std::setw`, left by earlier messages.
- Fixed the debugger hanging on stdin write or session reset when the child process does not read its stdin.
- Fixed Windows standard handles not being restored after a child process is launched.
- Fixed `DLClose()` reporting success instead of failure when `dlclose()` fails on macOS and Linux.
- Fixed Linux `DownloadSource()` accepting URLs without a host (e.g. `http:///path`).
- Fixed Windows `DownloadSource()` not reporting malformed UTF-8 URLs and ignoring `DNCDBG_HTTP_REQUEST_TIMEOUT`.
- Fixed macOS and Linux Diagnostic IPC I/O timeouts not taking effect and writes raising `SIGPIPE` on a closed connection.
- Fixed macOS and Linux Diagnostic IPC accepting socket names with a leading zero in the PID.
- Fixed Diagnostic IPC `ResumeRuntime()` reporting success for an error response with a non-failure HRESULT.
- Fixed expression evaluation throwing `std::out_of_range` on an empty identifier list: `ResolveIdentifiers()` now fails with `E_INVALIDARG`.
- Fixed data races on the `EvalWaiter` evaluation cancel and cross-thread dependency flags by making them atomic.
- Fixed a null `ICorDebugThreadEnum` dereference crash in `EvalWaiter` when `EnumerateThreads()` fails, and a completed evaluation result being discarded when the process exits before the waiter takes it.
- Fixed the evaluated method signature starting with a stray `", "` when a parameter's metadata lookup fails.
- Fixed `FindThisProxyFieldValue()` silently ignoring a field name metadata read failure.
- Fixed `SystemTypes::ManagedCallbackLoadModule()` duplicating cached classes when the CoreLib load callback repeats, and `SystemTypes::GetClass()` reporting `CORDBG_E_CLASS_NOT_LOADED` instead of `E_INVALIDARG` for an invalid system type.
- Fixed `TypeProxy` constructor detection using an empty type name when the proxy target class name lookup fails.
- Fixed `std::out_of_range` being thrown by `TypeProxy::GetDebuggerTypeProxyValue()` when a type's module has been unloaded, and by `WalkExtensionMethods()` for an extension method without parameters.
- Fixed `DereferenceAndUnboxValue()` and `IsEnumeration()` dereferencing a null debugger interface when the debugger reports success without a value.
- Fixed `GetNullableValue()` reading the metadata of a different value than the one its fields are read from.
- Fixed binary integer `/` and `%` crashing the debugger on division by zero or `int.MinValue / -1`.
- Fixed undefined and implementation-defined behavior in binary operators (signed overflow, negative shifts and shift conversions) and in unary `-` applied to `int.MinValue` or `long.MinValue`, now matching C# unchecked semantics.
- Fixed integer literal typing to follow C# suffix rules for values above `int.MaxValue`, `uint.MaxValue` and `long.MaxValue`.
- Fixed Windows `GetExeAbsPath()` truncating executable paths longer than 1024 characters.
- Fixed macOS `GetExePathImpl()` returning a relative or symbolic-link executable path instead of the canonical absolute path.
- Fixed `GetTempDir()` creating temporary files in the working directory when `TMPDIR` is empty on Unix, and reading past its buffer for paths longer than `MAX_PATH` on Windows.
- Fixed `GetParentPath()` returning the wrong parent for paths with several trailing separators.
- Fixed `RemoveExtension()` stripping extensions from directory names and from hidden file names such as `.bashrc`.
- Fixed `CreateICorValue()` creating a debugger value with an invalid element type for an uninitialized primitive value in release builds.
- Fixed `BinaryOperator()` treating a failed primitive operand read as an empty string.
- Fixed `CallBinaryOperator()` using a freed implicit cast operand after a failed overload call.
- Fixed `ManagedCallbackLoadModule()` leaking a module reference when the load callback repeats for the same module.
- Fixed `WalkGeneratedClassFields()` duplicating hoisted locals by checking used names with the parsed local name instead of the raw field name.
- Fixed `WalkIndexers()` and `WalkMethods()` resolving inherited generic parameters against the derived type's arguments instead of the base type's.
- Fixed `InitializeStaticFields()` marking a type as initialized when its static constructor lookup fails.
- Fixed `WalkStackVars()` reusing a possibly neutered frame, dereferencing a null IL frame when the frame query fails, and failing the whole locals list when a display class local's value is unavailable.
- Fixed combined `-DASAN=1 -DUBSAN=1` builds silently disabling AddressSanitizer and producing a broken `-fsanitize=address;undefined` linker option.
- Fixed Objective-C++ sources (macOS `.mm` files) not being instrumented by sanitizer builds.
- Fixed the expression parser rejecting comments inside expressions, such as `a /*c*/ + b` or `Foo(/*c*/ 1)`, by looking up children through grammar field names and skipping comment nodes.
- Fixed named arguments (e.g. `Foo(x: 1)`) being rejected as unknown argument modifiers; they now report as not implemented.
- Fixed conditional element access with multiple indexes (e.g. `a?[1, 2]`) emitting only one index.
- Fixed expression parsing failing on leading whitespace, since only trailing whitespace was trimmed.
- Fixed `packString()` asserting on invalid input instead of returning 0 as documented.
- Fixed `TryLoadModuleSymbols()` leaving the module symbol status unset when symbol loading fails, and leaking the PDB handle when the module base address lookup fails.
- Fixed Windows `launchSettings.json` files that cannot be opened when their path contains non-ASCII characters, by converting the path to UTF-16 before opening it.

<br>
<br>

## Version 1.4.0

#### DAP
- Added `linesStartAt1`, `columnsStartAt1` and `supportsMemoryReferences` support in Initialize Request.
- Added ReadMemory Request and Response.
- Added WriteMemory Request and Response.
- Added `supportsReadMemoryRequest` and `supportsWriteMemoryRequest` support in Capabilities.
- Added the `unhandled` exception filter for the SetExceptionBreakpoints Request (breaks on exceptions that are not handled by any handler on the call stack).
- Added wildcard support for exception conditions.
- Added hit condition support for `<N`, `<=N`, `==N`, `>N`, `N` or `>=N`, and `%N`, where `N` is an integer within the range 0 - 4294967295 (`%N` requires `N` greater than 0).
- Added `launchSettingsProfile` and `launchSettingsFilePath` support in Launch Request: the `commandName` (`Project` and `Executable`), `executablePath`, `workingDirectory`, `commandLineArgs`, `environmentVariables` and `applicationUrl` properties of the selected launchSettings.json profile are applied; the launch request `program`, `cwd`, `args` and `env` take precedence over the profile values (for more information, see [Launch Settings](docs/launch_settings.md)).
- Changed the `args` option of the Launch Request: a string value is now accepted and split into separate arguments using the same rules as the launchSettings.json `commandLineArgs` property (an array of strings is accepted as well).
- Changed exception breakpoint condition negation: a `!<exception type>` token now excludes only that exception type instead of enabling "break on all except" behavior; negation takes priority over positive conditions regardless of their order.
- Changed the unhandled exception behavior: the event is emitted by default, but an exception type excluded by a negated condition in the `unhandled` filter is ignored.
- Changed the `continue` response and `continued` event to report the actual `allThreadsContinued` value instead of deriving it from the `singleThread` argument.
- Renamed the `DNCDBG_REMOTECONSOLEPORT` environment variable, set in the `env` option of the Launch Request, to `DNCDBG_REMOTECONSOLE_PORT`.
- Changed the invalid `DNCDBG_REMOTECONSOLE_PORT` value handling: a non-numeric or out-of-range value now falls back to the default port (an error is logged) instead of failing the launch request.
- Fixed the function breakpoint name parsing in the SetFunctionBreakpoints Request: a name with a malformed parameter list (a missing closing parenthesis, an empty method name before the opening one, or extra characters after the closing one, e.g. `Foo(Bar)Baz`) now fails the request with an error message.

#### Added
- Added debugger configuration environment variables `DNCDBG_PDB_MMAP_POLICY`, `DNCDBG_INNER_EXCEPTION_WALK_LIMIT` and `DNCDBG_REMOTECONSOLE_PORT`.
- Added support for custom modifiers (`CustomMod*`) in literal field and local constant signatures.
- Added stripped-down [base64](https://github.com/tobiaslocker/base64) sources (commit 8d96a2a).
- Added special tokens for logpoint messages: `$FILEPOS`, `$FUNCTION`, `$ADDRESS`, `$TID`, `$PID`, `$TNAME`, `$CALLER`, `$CALLSTACK`, `$TICK` and `$HITCOUNT`.
- Added verbatim string literal (`@"..."`) support in expression evaluation: the evaluated value keeps the literal content as is, with doubled quotes collapsed into single quote characters and the optional `u8`/`U8` encoding suffix dropped.
- Added `--server[=port]` command-line option: the DAP protocol is served over a loopback TCP connection instead of stdin/stdout (default port 4711, valid range 1-65535).
- Added support for `StackTraceHiddenAttribute` on types and methods.
- Added support for interpolation format strings in Logpoints.
- Added TestStartAt0, TestMemoryReferences, TestReadWriteMemory, TestUnhandledExceptionFilter, TestInnerExceptionLimit, TestExceptionWildcardCondition, TestBreakpointHitCondition, TestLaunchSettings, TestServerDefaultPort and TestServerCustomPort.

#### Changed
- Updated tree-sitter version to 0.27.2.
- Updated tree-sitter-c-sharp version to 0.24.0.
- Split evalhelpers.h/.cpp into dedicated `evaluation/evalhelpers` modules (`formatspecifier`, `metadata`, `textwitheval` and `value` sources).
- Split evalstackmachine.h/.cpp into dedicated `evaluation/stackmachine` modules (public `stackmachine`, `run`, `internal_helpers` and per-logic-block `handler_*` sources; value creation helpers moved to `EvalExec`).
- Stripped the write, editor and delta functionality from the vendored `dnmd` metadata library, leaving it as a read-only parser.
- Stripped unused sources and build files from the vendored `diagnostics` tree (`src/shared`, `src/dbgshim` and `eng/native`), keeping only what the DNCDbg build requires; also dropped dead `include_directories` from `shared.cmake`.
- Moved literal field and local constant signature parsing into dedicated `metadata/sigparse` routines (`ParseLiteralFieldSig` and `ParseLiteralLocalSig`).
- Reused `ParseFieldSig` to detect the enum's underlying type when printing enum values instead of parsing the field signature manually.
- Replaced the mutex-guarded fake COM reference counting in `ManagedCallback` with `std::atomic`, matching the `InterlockedIncrement()`/`InterlockedDecrement()` semantics of real COM implementations.
- Switched the callbacks queue lambdas in `ManagedCallback` to by-value captures.
- Added an `E_POINTER` check to `QueryInterface()` and reused `Threads::GetId()` in `LogMessage()` instead of a direct `ICorDebugThread::GetID()` call.
- Reworked static constructor initialization detection in `walker_members`: JIT-based `.cctor` detection for plain IL modules, falling back to the MethodTable initialization flag check for ReadyToRun modules.
- Reduced allocations and copies in the config, debuginfo, expressionparser, metadata, protocol, types and utils layers.
- Replaced the per-request `std::async()` in the DAP command worker with a persistent executor thread.
- Replaced `std::ostringstream` and `std::function` in the metadata helpers with `std::string_view` parsing and templates, and reduced temporary string allocations when building type and method display names.
- Changed `GetBuiltInTypeName()` and `SigElementType::isAlias()` to use constexpr lookup tables instead of static hash maps, and made the `RenameToSystem()` and `RenameToCSharp()` helpers operate in place.
- Changed `DisableJMCByAttributes()` to look up class-level debugger attributes once per declaring class instead of once per method.
- Changed the `DNCDBG_STACKTRACE_LIMIT` environment variable range to 0 - 2147483647 (`INT_MAX`).
- Changed the child process I/O redirection: the stdout and stderr reader threads are now interruptible (a self-pipe on POSIX, events on Windows), so `Reset()`, `Exec()` and the destructor stop them even when the child process keeps its output pipes open.
- Reduced logger overhead: log messages below the configured log level are skipped without evaluating their arguments, the log level is stored atomically, and the log line header is formatted without `std::ostream` manipulators.
- Reused per-thread iconv descriptors in UTF-8 and UTF-16 conversions instead of opening a new descriptor on every call.
- Reduced copies and allocations in the stack frame walk: the frame function is resolved once per frame, the display method name is reused for the stack frame, small IL-to-native maps are read into a stack buffer, and stack frames are created in place.

#### Fixed
- Fixed startup failure on systems with no locales generated at all (e.g. a minimal Ubuntu chroot): fall back to the "C.UTF-8" or "C" locale when the environment locale is unavailable instead of exiting.
- Fixed incorrect uppercase conversion of non-ASCII input when the environment locale is not UTF-8 capable (e.g. a Docker container with `LANG` unset): verify the applied locale and fall back to the "C.UTF-8" or "C" locale otherwise.
- Fixed a resume handle leak when `ResumeProcess()` fails during the debuggee launch (the handle ownership is transferred to the caller by `CreateProcessForLaunch()`, so it is closed even if the resume fails).
- Fixed missing debug session cleanup on detach/terminate when the process is marked as attached but its `ICorDebug` process object is already missing.
- Fixed nondeterministic exception breakpoint matching when positive and negated conditions of different breakpoints conflict: negated conditions now take priority regardless of the iteration order of the breakpoints container.
- Fixed a lone `!` condition token (with no exception type after it) silently disabling exception breakpoints; such a token is now ignored.
- Fixed SIGSEGV (exit 139) in `exceptionInfo` when a getter throws during func-eval; exception members are now type-checked before use.
- Fixed the named-argument validation in `HasAssemblyDebuggerAttribute()`: the check used `&&` where `||` was needed, so it never ran. Assembly-level debugger attributes with an unexpected named argument are now rejected.
- Fixed a pointer overflow in the metadata attribute blob bounds check (`ReadString()`): the remaining length is now compared instead of forming an out-of-range pointer.
- Fixed an unsigned underflow when building the array rank suffix for a type with rank 0.
- Fixed the `struct`/`class` fallback name being overwritten with an empty string when a value type or class cannot be resolved.
- Fixed a signed integer overflow in `TryParseSlotIndex()` for slot indexes with 10 digits.
- Fixed a duplicated array suffix in type display names when the wrapped type could not be retrieved (`ResolveSingleType()` and `ResolveMDSingleType()`).
- Fixed a signed integer overflow in the `GetModules()` range check when `startModule` and `moduleCount` are large, and a negative `startModule` being passed to `std::next()`.
- Fixed a negative `moduleCount` in `GetModules()` producing an invalid iterator range; it now returns all modules starting from `startModule`, the same as for `0`.
- Fixed a heap buffer overflow when parsing module PDB information.
- Fixed case-sensitive source path comparison in the PDB lookup when `CASE_INSENSITIVE_FILENAME_COLLISION` is enabled.
- Fixed a library handle leak in `DbgShim` when an entry point lookup fails, and `DbgShim` being silently left half-initialized with null entry points when the executable path contains no directory separator; it now throws instead.
- Fixed the child process I/O redirection starting the child process even when the standard streams could not be redirected: the process is no longer launched in that case.
- Fixed data races in the Linux process exit watcher (`waitpid` hook): the tracked PID, exit code and stop flag are now atomic, the watcher is woken up immediately on cleanup instead of waiting for the next poll, and the process exit is reported only once.
- Fixed a crash in the exception call stack walk for frames that don't belong to any module.
- Fixed a crash on MDA notifications without a thread by using the controller instead.
- Fixed the last stopped thread ID being left invalid when the stopped thread's ID could not be retrieved; it is now reported as all threads.
- Fixed the SetVariable Request reporting `Variable name not found.` for an existing variable whose printed value is an empty string: the lookup result is no longer derived from the output buffer.
- Fixed the variables request failing entirely when the display name of an inherited member's owner type cannot be resolved; the member is now reported without the owner type suffix, the same as for an empty owner type name.

<br>
<br>

## Version 1.3.0

#### DAP
- Added `sourceReference` and `checksums` support in Source.
- Added `instructionReference`, `offset`, `column` and `endColumn` support in Breakpoint.
- Added `column` support in SourceBreakpoint.
- Added GotoTarget type.
- Added GotoTargets Request and Response.
- Added `goto` reason in Stopped Event.
- Added `supportsGotoTargetsRequest`, `supportsSingleThreadExecutionRequests`, `supportsLoadedSourcesRequest`, `supportsBreakpointLocationsRequest` and `supportsRestartRequest` support in Capabilities.
- Added Goto Request and Response.
- Added `singleThread` support in Continue, Next, StepIn and StepOut Requests.
- Added Source Request and Response.
- Added LoadedSource Event.
- Added LoadedSources Request and Response.
- Added BreakpointLocation type.
- Added BreakpointLocations Request and Response.
- Added Restart Request and Response.
- Added `sourceFileMap`, `stopAtEntry`, `justMyCode`, `enableStepFiltering`, `expressionEvaluationOptions` and `suppressJITOptimizations` support in Attach Request.
- Added support for `attach` and `launch` requests sent after the `initialize`-`configurationDone` request sequence.
- Added Detach Request and Response (not part of the DAP specification).
- Added `noDebug` support in Launch Request.
- Removed `threadId` from Pause Response, according to the DAP specification.
- Fixed pause response order: send response before `stopped` event (DAP specification).
- Fixed initialization response sequence: `attach` and `launch` responses are now sent only after the `configurationDone` response, with the proper attach/launch status, even when these requests were sent before the `configurationDone` request (for more info see: [Launch Sequencing](https://microsoft.github.io/debug-adapter-protocol/overview.html)).
- Fixed `detach` request handling for launched processes: the debugger now detaches and keeps the process running instead of rejecting the request.

#### Added
- Added checksum-based source file matching for source breakpoint resolution, falling back to path comparison when checksums are unavailable.
- Added support for source breakpoints on columns.
- Added "Jump to Cursor" (Goto / Set Next Statement) feature support.
- Added `>>>` unsigned right shift operator support in expression evaluation.
- Added single-thread execution and stepping support.
- Added embedded sources support.
- Added access to the `HasValue` and `Value` members of nullable values in expression evaluation.
- Added member access on string and array values in expression evaluation (e.g. `testString.Length`, `testArray.Length`).
- Added member access on values with DebuggerTypeProxy attribute in expression evaluation.
- Added null assignment support for reference-type variables and properties.
- Added .NET Diagnostic IPC protocol client (ResumeRuntime command) for resuming a runtime suspended on its default diagnostics endpoint.
- Added resuming a runtime suspended on its default diagnostics endpoint during attach.
- Added [Source Link](https://github.com/dotnet/sourcelink/blob/main/README.md) support.
- Added support for restarting the debug session.
- Added debugger configuration environment variables `DNCDBG_STACKTRACE_LIMIT`, `DNCDBG_DAP_REQUEST_TIMEOUT`, `DNCDBG_NORMAL_EVAL_TIMEOUT`, `DNCDBG_ABORT_EVAL_TIMEOUT`, `DNCDBG_HTTP_REQUEST_TIMEOUT`, `DNCDBG_MEMBERS_PER_PAGE_LIMIT`, `DNCDBG_STARTUP_TIMEOUT`, `DNCDBG_TERMINATION_TIMEOUT`, and `DNCDBG_ROOTHIDDEN_WALK_LIMIT`.
- Added proper dictionary items display.
- Added support for "Run Without Debugging" (the debugger provides only process launching, stdin/stdout/stderr control, exit code gathering, and termination).
- Added member access through members marked with `DebuggerBrowsableState.RootHidden` in expression evaluation.
- Added `nint`/`nuint` literal fields support in expression evaluation.
- Added `nint`/`nuint` predefined type values support in expression evaluation.
- Added limited support for `ThreadStatic` field default values (generic types are not supported).
- Added TestBreakpointColumn, TestGoto, TestSingleThreadExec, TestEmbeddedSources, TestStackTrace, TestBreakpointLocations, TestAttachToSuspend, TestSourceLink, TestRestartLaunch, TestRestartAttach, TestLaunchSequence, TestAttachSequence, TestMultipleLaunch, TestMultipleAttach, TestNoDebugRestart, TestNoDebugStdIO and TestThreadStatic.

#### Changed
- Updated tree-sitter version to 0.27.1.
- Updated diagnostics version to v10.0.750501.
- Minimized the tree-sitter C# grammar to expression-evaluation constructs, shrinking parser.c and binary/memory usage.
- Renamed TestTracePoint to TestLogpoints to match VS Code terminology.
- Updated float and double value display to the shortest round-trip representation, matching the C# default floating-point formatting (e.g. `9.9` instead of `9.8999996`, `1E+09` instead of `1e+09`).
- Updated object display to escape special characters in the overridden `ToString()` output, matching string value escaping.
- Reworked attach to the `RegisterForRuntimeStartup` callback flow, replacing the `EnumerateCLRs`-based runtime discovery.
- Reworked static member resolution in expression evaluation to walk static members through metadata instead of allocating a type object via function evaluation.
- Updated metadata enumeration loops to explicitly check for `S_OK` instead of `SUCCEEDED()`.
- Reworked constructor token collection to enumerate `.ctor` and `.cctor` methods by name, avoiding per-method name and attribute checks.

#### Removed
- Removed unused code.
- Removed the type object cache used for static member resolution.

#### Fixed
- Fixed constructor display in stack traces (`.ctor` and `.cctor`).
- Fixed SetVariable to accept non-negative `long` constant expressions for `ulong` variables (implicit constant expression conversions, ECMA-334).
- Fixed breakpoint on first line of method nested in constructor being moved to constructor's declaration line.
- Fixed pause selecting a thread without user code as the last stopped thread; now the first thread with a valid user source location is preferred.
- Fixed crash in `CheckBreakpointHit()` when `setBreakpoints`/`setFunctionBreakpoints` mutates breakpoint containers while the debuggee is running.
- Fixed "Innermost exception" in exception description to report the last exception in the InnerException chain instead of the direct inner exception.
- Fixed stack trace when stopped in a catch block showing throw-site frames that had already been unwound by the exception in addition to the catch frames.
- Fixed assignment for nullable values and ensured Nullable<T> storage is cleared.
- Fixed indexer lookup when arguments have array element types.
- Fixed indexer properties being listed as regular members when walking object members.
- Fixed element access evaluation to resolve indexers by property metadata instead of the `get_Item` name heuristic, enabling indexers with non-standard getter names (e.g. `string[0]` uses `Chars`).
- Fixed Launch Request handling of optional `env` and `sourceFileMap` options: switched from `at()` to `find()`.
- Fixed cleanup ordering between process exit and terminate.
- Fixed swapped I1/U1 aliases in signature parsing.
- Fixed static parameterized properties (static indexers) being listed as regular members when walking static members.
- Fixed infinite walk on circular references through members marked with `DebuggerBrowsableState.RootHidden`.
- Fixed async `Main` entry breakpoint setup to actually check the enclosing class of the `<Main>d__N` state machine type (the check was always false, so a state machine from an unrelated class could be picked when several classes declare `Main`).

<br>
<br>

## Version 1.2.0

#### DAP
- Added support for the `allowToString` configuration option in Launch Request (part of `ExpressionEvaluationOptions`).
- Added support for the `showRawValues` configuration option in Launch Request (part of `ExpressionEvaluationOptions`).
- Added `memoryReference` support in Variable and Evaluate Response.
- Added `instructionPointerReference` support in StackFrame.
- Added `presentationHint` support in StackFrame.
- Removed broken implementation of `filter`, `start` and `count` from Variables Request.
- Removed broken implementation of `namedVariables` from Evaluate Response.
- Removed broken implementation of `namedVariables` and `indexedVariables` from Scope.
- Removed broken implementation of `namedVariables` and `indexedVariables` from Variable.

#### Added
- Added support for in/ref/out parameter modifiers in method signatures.
- Added support for retrieving method parameters in non-user code frames.
- Added support for `System.Guid` type formatting (displays as human-readable string).
- Added support for `DebuggerBrowsableAttribute` state `Never` to fields.
- Added support for `DebuggerBrowsableAttribute` state `RootHidden` to fields and properties.
- Added support for `DebuggerTypeProxyAttribute` to classes, structures and assemblies.
- Added support for `ac`, `h`, `nq`, `raw` and `hidden` format specifiers in expression evaluation result display.
- Added support for `DebuggerDisplayAttribute` to enumerations, classes, structures, fields, properties and assemblies.
- Added metadata-based async kickoff method detection for non-user code frames.
- Added BCL collection interface support for arrays and strings in extension method resolution.
- Added support for plain object creation expressions (new T(...)) in expression evaluation.
- Added walking base types when collecting interfaces for extension method resolution.
- Added using-directive awareness to type resolution.
- Added namespace alias (`using X = Y;`) resolution to type lookup.
- Added generic type argument resolution to display name rendering.
- Added support for `using` type aliases (AliasType) in expression evaluation.
- Added support for `using static` type import (ImportType) in expression evaluation.
- Added paging for child variables, fetching members in batches of 25 with a `[More]` continuation entry.
- Added decimal literal support to local constant evaluation.
- Added TestUnhandledExceptionInstance, TestMethodParameters, TestMethodParameters_NoJMC, TestStackTraceWinForm, TestDebuggerBrowsable, TestDebuggerTypeProxy, TestDebuggerRawValues, TestFormatSpecifiers, TestFormatSpecifiersAc, TestDebuggerDisplay, TestObjectCreation and TestImports.

#### Changed
- Replaced manual exception tracking with ICorDebugThread4::HasUnhandledException().
- Renamed TestUnhandledException to TestUnhandledExceptionStatic.
- Improved stack trace readability by hiding internal managed-to-native and native-to-managed transition frames.
- Refactored PrintDecimalValue to use direct memory read instead of metadata iteration.
- Used overridden `ToString()` for object variable display.
- Updated tree-sitter version to 0.26.13.
- Refactored extension method lookup into callback-based WalkExtensionMethods.
- Cached extension methods per module, populated on module load and cleared on unload, to avoid scanning all modules on each evaluation.
- Refactored breakpoint condition/trace eval to use EvalStackMachine directly.
- Improved custom attribute detection.
- Refactored ResolveTypeParameters to detect circular type dependencies.
- Pinned heap values via GC handles to survive evaluations on break.
- Updated GSL version to 5.0.0.

#### Removed
- Removed stderr output from PDBReader::GetStateMachineMethods if no async methods were found.
- Removed unused code.

#### Fixed
- Fixed argument enumeration for instance methods in stack trace code.
- Fixed stack walk corruption on macOS arm64 by caching frames before JMC queries.
- Fixed error handling for non-existent method evaluation requests when `allowImplicitFuncEval` is disabled.
- Fixed error handling in static-member detection.
- Fixed type resolution corruption in `ResolveTypeParameters` where a partial type match in one module would corrupt the identifier start index for subsequent modules.
- Fixed `FindType` to avoid committing partial identifier-match state on failure by using a temporary index.
- Fixed inherited member name-change logic to avoid displaying an empty string instead of the corresponding base type.
- Fixed method search for built-in types `nint` (System.IntPtr), `nuint` (System.UIntPtr) and arrays (System.Array).
- Fixed generic method overload resolution to match explicit type-argument arity.
- Fixed extension method generic type argument resolution.
- Fixed incorrect error handling in GetFrontStackEntryType.
- Fixed display name resolution for nested generic types (e.g. List<List<List<int>>>).
- Fixed static method resolution to use fully-qualified display type names including generic arguments.

<br>
<br>

## Version 1.1.0

#### DAP
- Changed Attach Request, field 'processId' must be a number only now.
- Added `logMessage` support in SourceBreakpoint.
- Added `console` configuration option with `internalConsole`, `remoteConsole` and `externalTerminal` support in Launch Request (for more info see: [Inputting text into the target process](docs/inputting_text.md)).
- Added `DNCDBG_CONSOLE` and `DNCDBG_REMOTECONSOLEPORT` variables in `env` option support in Launch Request.
- Added `suppressJITOptimizations` configuration option support in Launch Request (for more info see: [Suppress JIT Optimizations](https://code.visualstudio.com/docs/csharp/debugger-settings#_suppress-jit-optimizations)).
- Added `sourceFileMap` configuration option support in Launch Request (for more info see: [Source File Map](https://code.visualstudio.com/docs/csharp/debugger-settings#_source-file-map)).

#### Added
- Added more nullable evaluation tests.
- Added debugger pseudo-variable `$pid`.
- Added debugger pseudo-variable `$tid`.
- Added assertions for narrowing conversions.
- Added defensive asserts to switch default branches.
- Added shrunk [tree-sitter](https://github.com/tree-sitter/tree-sitter) sources v0.26.10.
- Added shrunk [tree-sitter-c-sharp](https://github.com/tree-sitter/tree-sitter-c-sharp) sources v0.23.5.
- Added support for inspecting primary constructor parameters.
- Added shrunk [DNMD](https://github.com/AaronRobinsonMSFT/DNMD) sources commit 51ebc20.
- Added merging of consecutive constructor sequence points when gathering source method ranges.
- Added shrunk [miniz](https://github.com/richgel999/miniz) sources v3.1.2.
- Added embedded PDB support.
- Added state machine method mapping support.
- Added support for UB Sanitizer builds.
- Added TestTracePoint, TestRemoteConsole, TestSourceFileMap, TestEvaluatePrimitiveUnary, TestEvaluatePrimitiveBinary, TestArgs and TestEmbeddedPDB.

#### Changed
- Improved ManagedDebugger attach/launch logic.
- Enabled Nullable inspection for complex types.
- Optimized boolean/primitive value handling with size assertions.
- Updated diagnostics source version to 10.0.731102.
- Simplified decimal type parsing in print code.
- Replaced managed Roslyn parser with native tree-sitter implementation.
- Implemented native unary operators for managed primitive types.
- Implemented native binary operators for managed primitive types.
- Implemented native UTF-8 string to uppercase conversion.
- Implemented native PDB reader.
- New PDB search sequence: debugger will check PDB path stored in DLL, PDB file in DLL's directory, and PDB file in debugger's directory.
- Replaced all managed C# code with native C++ implementation.
- Cleaned up async method call stacks by hiding internal state machine frames.
- Improved async method name display in stack traces by resolving original method names from state machine MoveNext methods.
- Prevented debugger from breaking on internal async state machine exception rethrow.
- Refactored stack trace unwinding for async exception rethrows.

#### Removed
- Removed unused code.

#### Fixed
- Fixed work on Linux musl OSes.
- Fixed Windows x86 build.
- Fixed macOS arm64 and x86_64 builds (iconv proper detection).
- Fixed Windows arm64 architecture detection during the build process.
- Fixed macOS debuggee process exit code retrieval by using kqueue with NOTE_EXITSTATUS.
- Fixed binary operators logic.
- Fixed index casting logic in managed expressions to properly support all integer types.
- Fixed implicit casting logic in managed expressions to properly support all primitive types.
- Fixed argument handling for paths with trailing backslash.

<br>
<br>

## Version 1.0.0
Changes compared to [NetCoreDbg](https://github.com/Samsung/netcoredbg) version 3.1.3 codebase.

#### DAP
- Added `allowImplicitFuncEval` configuration option support in Launch Request (analog MSVS option: `Enable property evaluation and other implicit function calls`) https://github.com/OmniSharp/omnisharp-vscode/issues/3173
- Added `hitBreakpointIds` support in Stopped Event.
- Added `hitCondition` support in SourceBreakpoint and FunctionBreakpoint.
- Added `isOptimized` support in Module.
- Added `isUserCode` support in Module.
- Added `symbolFilePath` support in Module.
- Added Module Event with `removed` reason on module unload.
- Added Process Event with `attach` start method on attach to debuggee process.
- Added `pointerSize` support in Process Event.
- Added `addressRange` support in Module.
- Added Modules Request support.
- Added `removed` reason support in Breakpoint Event.
- Added Breakpoint Event on changed breakpoint `condition` or `hitCondition`.
- Fixed Cancel Request, `requestId` is optional parameter now.

#### Added
- Added TestStdIO.
- Added TestModules.
- Added tests for Release build.
- Added shrunk [diagnostics](https://github.com/dotnet/diagnostics) sources v9.0.661903, dbgshim library build now during debugger build.
- Added clang-tidy checks.
- Added cppcheck checks.
- Added StartupCallback error processing code.
- Added case-insensitive file name collision for all OSes.
- Added display of method parameters in stack traces.
- Added display of active CLR internal frames in stack traces.
- Added proper Just My Code-enabled stack traces.
- Added source and function breakpoints reset during module unload.
- Added `--loglevel` launch option for setup minimal log level output.
- Added end-pointer bounds checking to metadata signature parsing.
- Added local constant (literal) variable evaluation implementation.

#### Changed
- Replaced VSCode to DAP (variables, class names, tests, etc).
- Refactored test-suite.
- Updated nlohmann/json source version to 3.12.0
- Improved and refactored debugger source code.
- Updated package references for managed part.
- Switched to C++17 standard.
- Launch option `engineLogging` renamed to `logProtocol`.
- Managed unwinder will ignore fails on particular frames now and continue unwind.
- Improved managed class constructors related logic for source breakpoints.

#### Removed
- Removed debug build support for .NET Core 2.1.
- Removed build dependency from runtime/coreclr sources.
- Removed getvscodecmd tool.
- Removed MI/GDB and CLI protocols and tests.
- Removed Tizen OS support (rpm build routines, scripts, dlog logging, etc).
- Removed mixed-mode (interop) debugger parts (this part was proof of concept, not really sure when it will be usable in netcoredbg).
- Removed linenoise from third-party.
- Removed GenErrMsg build.
- Removed Hot Reload feature (since it works only with MI/GDB protocol with MSVS Tizen plugin).
- Removed unused code.
- Removed code duplication in test-suite.
- Removed iprotocol interface (since debugger have only one protocol now).
- Removed idebug interface.
- Removed PAL_STDCPP_COMPAT related code (since it removed from runtime/diagnostics sources now).
- Removed server mode, removed `server` launch option.
- Removed launch options `interpreter`, `command`, `run` and `attach`.
- Removed string_view implementation (switched to std::string_view).
- Removed rwlock implementation (switched to std::shared_mutex).
- Removed escaped string code (nlohmann/json have it implemented now).
- Removed wrong assertion `startLine != other.startLine || startColumn != other.startColumn' (C# record classes related issue).
- Removed Utility::Size() implementation (switched to std::size()).
- Removed span implementation (switched to gsl::span).

#### Fixed
- Fixed extra qualification on Evaluator methods.
- Fixed C++ reserved names usage in code (two underscores usage as name prefix).
- Fixed coding style to Microsoft with clang-format.
- Fixed clang warnings [-Wnontrivial-memcall].
- Fixed error C4242 in Windows build.
- Fixed code performance (removed object copying).
- Fixed header include cycle.
- Fixed logic bug in TryParseSlotIndex method.
- Fixed bug in corhost related logic (TPA list creation).
- Fixed some methods `void *&` (`PVOID &`) parameters to `void **`.
- Fixed stack trace for exceptions in async methods (exception rethrow with `System.Runtime.ExceptionServices.ExceptionDispatchInfo.Throw()`).
- Fixed exception type name fail handling logic in GetExceptionDetails().
- Fixed disable JIT optimization related logic.
- Fixed constant field (literal) evaluation logic.
- Fixed entry breakpoint logic, will not double break in case some source breakpoint is also set to first line of Main() method.
- Fixed function breakpoint logic, will not double break in case some source breakpoint is also set to first line of method.
- Fixed undefined behavior in evaluation code.
- Fixed memory leaks in process creation and generic evaluation code.
- Fixed partial path matches.
