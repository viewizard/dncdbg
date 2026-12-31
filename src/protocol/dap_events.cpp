// Copyright (c) 2018-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "protocol/dap_events.h"
#include "protocol/internal_helpers.h"
#include "protocol/to_json.h" // NOLINT(misc-include-cleaner)
#include <cassert>
#include <climits>
#include <utility>

// for convenience
using nlohmann::json;

namespace DNCDbg::DAP
{

void EmitProcessEvent(DWORD processId, const std::string &name, StartMethod startMethod)
{
    json body = json::object();

    body.emplace("name", name);
    body.emplace("systemProcessId", processId);
    body.emplace("isLocalProcess", true);
    body.emplace("pointerSize", sizeof(void *) * CHAR_BIT);

    switch (startMethod)
    {
        case StartMethod::Attach:
            body.emplace("startMethod", "attach");
            break;
        case StartMethod::Launch:
            body.emplace("startMethod", "launch");
            break;
        default:
            assert(false);
            break;
    }

    EmitEvent("process", std::move(body));
}

void EmitStoppedEvent(const StoppedEvent &event)
{
    json body = json::object();

    switch (event.reason)
    {
        case StoppedEventReason::Step:
            body.emplace("reason", "step");
            break;
        case StoppedEventReason::Breakpoint:
            body.emplace("reason", "breakpoint");
            break;
        case StoppedEventReason::Exception:
            body.emplace("reason", "exception");
            break;
        case StoppedEventReason::Pause:
            body.emplace("reason", "pause");
            break;
        case StoppedEventReason::Entry:
            body.emplace("reason", "entry");
            break;
        case StoppedEventReason::Goto:
            body.emplace("reason", "goto");
            break;
    }

    // Note, `description` is not used at the moment, only `reason` is provided.

    if (!event.text.empty())
    {
        body.emplace("text", event.text);
    }

    body.emplace("threadId", static_cast<int>(event.threadId));
    body.emplace("allThreadsStopped", event.allThreadsStopped);

    if (!event.hitBreakpointIds.empty())
    {
        body.emplace("hitBreakpointIds", event.hitBreakpointIds);
    }

    EmitEvent("stopped", std::move(body));
}

void EmitExitedEvent(const ExitedEvent &event)
{
    json body = json::object();
    body.emplace("exitCode", event.exitCode);
    EmitEvent("exited", std::move(body));
}

void EmitTerminatedEvent()
{
    EmitEvent("terminated", json::object());
}

void EmitContinuedEvent(ThreadId threadId, bool allThreadsContinued)
{
    json body = json::object();

    if (threadId)
    {
        body.emplace("threadId", static_cast<int>(threadId));
    }

    body.emplace("allThreadsContinued", allThreadsContinued);
    EmitEvent("continued", std::move(body));
}

void EmitThreadEvent(const ThreadEvent &event)
{
    json body = json::object();

    switch (event.reason)
    {
        case ThreadEventReason::Started:
            body.emplace("reason", "started");
            break;
        case ThreadEventReason::Exited:
            body.emplace("reason", "exited");
            break;
        default:
            assert(false);
            return;
    }

    body.emplace("threadId", static_cast<int>(event.threadId));

    EmitEvent("thread", std::move(body));
}

void EmitModuleEvent(const ModuleEvent &event)
{
    json body = json::object();

    switch (event.reason)
    {
        case ModuleEventReason::New:
            body.emplace("reason", "new");
            break;
        case ModuleEventReason::Changed:
            body.emplace("reason", "changed");
            break;
        case ModuleEventReason::Removed:
            body.emplace("reason", "removed");
            break;
    }

    body.emplace("module", event.module);

    EmitEvent("module", std::move(body));
}

void EmitLoadedSourceEvent(const LoadedSourceEvent &event)
{
    json body = json::object();

    switch (event.reason)
    {
        case LoadedSourceEventReason::New:
            body.emplace("reason", "new");
            break;
        case LoadedSourceEventReason::Changed:
            body.emplace("reason", "changed");
            break;
        case LoadedSourceEventReason::Removed:
            body.emplace("reason", "removed");
            break;
    }

    body.emplace("source", event.source);

    EmitEvent("loadedSource", std::move(body));
}

void EmitOutputEvent(const OutputEvent &event)
{
    json body = json::object();

    switch (event.category)
    {
        case OutputCategory::Console:
            body.emplace("category", "console");
            break;
        case OutputCategory::StdOut:
            body.emplace("category", "stdout");
            break;
        case OutputCategory::StdErr:
            body.emplace("category", "stderr");
            break;
    }

    if (!event.source.IsNull())
    {
        body.emplace("source", event.source);
        body.emplace("line", ToClientLine(event.line));
        body.emplace("column", ToClientColumn(event.column));
    }

    body.emplace("output", event.output);

    EmitEvent("output", std::move(body));
}

void EmitBreakpointEvent(const BreakpointEvent &event)
{
    json body = json::object();

    switch (event.reason)
    {
        case BreakpointEventReason::New:
            body.emplace("reason", "new");
            break;
        case BreakpointEventReason::Changed:
            body.emplace("reason", "changed");
            break;
        case BreakpointEventReason::Removed:
            body.emplace("reason", "removed");
            break;
    }

    body.emplace("breakpoint", event.breakpoint);

    EmitEvent("breakpoint", std::move(body));
}

void EmitInitializedEvent()
{
    EmitEvent("initialized", json::object());
}

void EmitCapabilitiesEvent()
{
    json body = json::object();
    json capabilities = json::object();

    AddCapabilitiesTo(capabilities);

    body.emplace("capabilities", std::move(capabilities));

    EmitEvent("capabilities", std::move(body));
}

} // namespace DNCDbg::DAP
