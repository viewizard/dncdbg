// Copyright (c) 2018-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef PROTOCOL_DAP_H
#define PROTOCOL_DAP_H

#include <string>

namespace DNCDbg::DAP
{

// Implements the DAP protocol command loop: reads requests from the input stream, dispatches them for execution,
// and emits responses. Returns after the "disconnect" command or when the input stream is closed.
void CommandLoop();

// Opens the DAP protocol log file at `path`, replacing a previously opened log. An existing file is truncated; a
// file that cannot be opened leaves protocol logging off. An empty path is ignored, so it never closes a log that
// is already open.
void OpenProtocolLog(const std::string &path);

// Closes the DAP protocol log file, flushing the buffered messages. Calling it when no log is open is harmless.
void CloseProtocolLog();

} // namespace DNCDbg::DAP

#endif // PROTOCOL_DAP_H
