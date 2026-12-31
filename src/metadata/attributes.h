// Copyright (c) 2022-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef METADATA_ATTRIBUTES_H
#define METADATA_ATTRIBUTES_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/utf.h"
#include <string>
#include <string_view>
#include <vector>

namespace DNCDbg
{

struct DebuggerAttribute
{
    // https://docs.microsoft.com/en-us/dotnet/api/system.diagnostics.debuggernonusercodeattribute
    // This attribute suppresses the display of these adjunct types and members in the debugger window and
    // automatically steps through, rather than into, designer provided code.
    static const WSTRING &GetNonUserCode()
    {
        static const WSTRING nonUserCode = W("System.Diagnostics.DebuggerNonUserCodeAttribute");
        return nonUserCode;
    }
    // Check `DebuggerStepThroughAttribute` for method and class.
    // https://docs.microsoft.com/en-us/dotnet/api/system.diagnostics.debuggerstepthroughattribute
    // Instructs the debugger to step through the code instead of stepping into the code.
    static const WSTRING &GetStepThrough()
    {
        static const WSTRING stepThrough = W("System.Diagnostics.DebuggerStepThroughAttribute");
        return stepThrough;
    }
    // https://docs.microsoft.com/en-us/dotnet/api/system.diagnostics.debuggerhiddenattribute
    // ... debugger does not stop in a method marked with this attribute and does not allow a breakpoint to be set in
    // the method. https://docs.microsoft.com/en-us/dotnet/visual-basic/misc/bc40051
    // System.Diagnostics.DebuggerHiddenAttribute does not affect 'Get' or 'Set' when applied to the Property
    // definition. Apply the attribute directly to the 'Get' and 'Set' procedures as appropriate.
    static const WSTRING &GetHidden()
    {
        static const WSTRING hidden = W("System.Diagnostics.DebuggerHiddenAttribute");
        return hidden;
    }
    // https://learn.microsoft.com/en-us/dotnet/api/system.runtime.compilerservices.asyncstatemachineattribute
    // Indicates whether a method is marked with the async modifier.
    static const WSTRING &GetAsyncStateMachine()
    {
        static const WSTRING asyncStateMachine = W("System.Runtime.CompilerServices.AsyncStateMachineAttribute");
        return asyncStateMachine;
    }
    // https://docs.microsoft.com/en-us/dotnet/api/system.diagnostics.debuggerbrowsableattribute
    // Determines if and how a member is displayed in the debugger variable windows.
    static const WSTRING &GetDebuggerBrowsable()
    {
        static const WSTRING debuggerBrowsable = W("System.Diagnostics.DebuggerBrowsableAttribute");
        return debuggerBrowsable;
    }
    // https://learn.microsoft.com/en-us/dotnet/api/system.diagnostics.stacktracehiddenattribute
    // Types and methods marked with StackTraceHidden are omitted from the stack trace.
    static const WSTRING &GetStackTraceHidden()
    {
        static const WSTRING stackTraceHidden = W("System.Diagnostics.StackTraceHiddenAttribute");
        return stackTraceHidden;
    }
    // https://learn.microsoft.com/en-us/dotnet/api/system.diagnostics.debuggertypeproxyattribute
    // Specifies the display proxy for a type.
    static constexpr std::string_view TypeProxy = "System.Diagnostics.DebuggerTypeProxyAttribute..ctor";
    // https://learn.microsoft.com/en-us/dotnet/api/system.diagnostics.debuggerdisplayattribute
    // Determines how a class or field is displayed in the debugger variable windows.
    static constexpr std::string_view Display = "System.Diagnostics.DebuggerDisplayAttribute..ctor";
};

// https://github.com/dotnet/runtime/blob/737dcdda62ca847173ab50c905cd1604e70633b9/src/libraries/System.Private.CoreLib/src/System/Diagnostics/DebuggerBrowsableAttribute.cs#L16
enum class DebuggerBrowsableState : uint32_t // NOLINT(performance-enum-size)
{
    Never = 0,
    Expanded = 1,
    Collapsed = 2,
    RootHidden = 3
};

bool HasAttribute(IMetaDataImport *pMDImport, mdToken tok, const WSTRING &attrName);
bool HasAttribute(IMetaDataImport *pMDImport, mdToken tok, const std::vector<WSTRING> &attrNames);
bool HasAttribute(IMetaDataImport *pMDImport, mdToken tok, const WSTRING &attrName, std::string &attrText);
DebuggerBrowsableState GetDebuggerBrowsableAttributeState(IMetaDataImport *pMDImport, mdToken tok);

// Debugger Attributes only (DebuggerTypeProxyAttribute or DebuggerDisplayAttribute)
bool HasDebuggerAttribute(IMetaDataImport *pMDImport, mdToken tok, std::string_view attrName, std::string &output);
bool HasAssemblyDebuggerAttribute(IMetaDataImport *pMDImport, mdToken tok, std::string_view attrName,
                                  const std::string &detectTypeName, std::string &output);

} // namespace DNCDbg

#endif // METADATA_ATTRIBUTES_H
