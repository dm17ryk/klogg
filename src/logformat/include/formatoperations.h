// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02b: the profile operations behind the list_formats, get_format, validate_format and put_format
// commands. Commander, the CLI, the native MCP and the Python client all reach them with the same
// request map and get the same payload, so their results agree by construction.

#include "logformatregistry.h"
#include <QVariantMap>
#include <functional>

namespace cilogg::logformat {

struct FormatCommandResult {
    bool ok = false;
    // Success: the operation's payload. Failure: {"reason": code, "fieldId"?: path, "message"?: text}.
    QVariantMap payload;
};

// Called after every successful put_format (unchanged content included), to store the profiles;
// its error is reported in the payload ("persisted": false, "persistError"), the publication itself
// stands. Without it nothing is stored and "persisted" is false.
using PersistFormats = std::function<cilogg::DataStatus()>;

bool isFormatOperation( const QString& operation );

// Shared by every format command (sourceformat.h too): a failed result, and a revision argument
// (a positive canonical decimal string, as the profile codec writes revisions).
FormatCommandResult formatCommandFailure( const QString& reason, const QString& fieldId = {},
                                          const QString& message = {} );
std::optional<quint64> parseRevisionArgument( const QVariant& value );

// list_formats  {}                                    -> {"formats": [summary...]}
// get_format    {id, revision?}                       -> {"format": profile}
// validate_format {format}                            -> {"valid", "format"?, "error"?, "samples"}
// put_format    {format, expectedRevision?}           -> {"id", "revision", "published", "persisted"}
// Revisions are decimal strings. A profile's sample assertions must hold for put_format.
FormatCommandResult executeFormatOperation( LogFormatRegistry& registry, const QString& operation,
                                            const QVariantMap& arguments,
                                            const PersistFormats& persist = {} );

} // namespace cilogg::logformat
