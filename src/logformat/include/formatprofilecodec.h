// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02: strict version-1 JSON codec of a format profile. Decoding rejects unknown members and
// reports the JSON path of the first problem; an unknown future schemaVersion fails with the
// supported range instead of being read partially.

#include "logformatdefinition.h"
#include <QByteArray>
#include <QJsonObject>

namespace cilogg::logformat {

// At most ProfileLimits::MaxProfileBytes of UTF-8 JSON holding one profile object.
DataResult<LogFormatDefinition> decodeFormatProfile( const QByteArray& json );
DataResult<LogFormatDefinition> decodeFormatProfile( const QJsonObject& wire );

// Every member is written, in a fixed shape, so encode(decode(x)) is stable. The revision is
// written as a decimal string, and only once the definition is published (revision > 0).
QJsonObject encodeFormatProfile( const LogFormatDefinition& definition );
QByteArray encodeFormatProfileJson( const LogFormatDefinition& definition );

} // namespace cilogg::logformat
