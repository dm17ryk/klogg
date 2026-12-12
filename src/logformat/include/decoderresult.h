// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// MD03 (issue #61): the result of decoding one message, shared by every decoder backend (legacy
// JSON previews first; TShark/Lua and Python sessions and the decode job later). A result carries
// no widget and no process handle, so the GUI, CLI, MCP and jobs read the same thing.
//
// Its four states are independent: a message can be complete but fail its integrity check, or
// reassembled yet cut off at a limit. Field offsets and widths are exact, non-negative integers in
// the result's offsetSpace; a field without one has none (not -1).

#include "dataresult.h"
#include "fieldvalue.h"

#include <QString>
#include <QVariantMap>
#include <optional>
#include <vector>

namespace cilogg::logformat {

inline constexpr int DecodedMessageVersion = 1;
// Bounds for a result read back from the wire; a decoder's own limits are tighter.
inline constexpr int MaxDecodedFieldDepth = 64;
inline constexpr int MaxDecodedFields = 65536;

// Whether all of the message was decoded: Truncated stops at a limit, Failed decoded nothing.
enum class DecodeCompleteness { Complete, Truncated, Failed };
// Whether a check (checksum, length, signature) passed; Unchecked when the decoder has none.
enum class DecodeIntegrity { Unchecked, Valid, Invalid };
// How the bytes became one message: one fragment, several, or a partial assembly.
enum class DecodeAssembly { Single, Reassembled, Partial };
// Whether the values are exact or the decoder had to approximate or drop detail.
enum class DecodeFidelity { Exact, Lossy };

enum class DecodedFieldStatus { Decoded, Skipped, DecodeError, MatchError, Error };

struct DecodedField {
    QString name;
    // What a person reads: the formatted value or the status text.
    QString display;
    // The source text or bytes the value came from.
    QString raw;
    // Longer explanation, for example where a decode error happened.
    QString detail;
    std::optional<qint64> offset;
    std::optional<qint64> width;
    // The exact typed value, when the decoder knows one.
    std::optional<FieldValue> value;
    DecodedFieldStatus status = DecodedFieldStatus::Decoded;
    std::vector<DecodedField> children;
};

struct DecodedMessage {
    // The decoder definition, for example a preview name.
    QString decoder;
    // The backend that ran it, for example json_preview.
    QString backend;
    // What field offsets count from, for example legacy_preview_buffer.
    QString offsetSpace;
    DecodeCompleteness completeness = DecodeCompleteness::Complete;
    DecodeIntegrity integrity = DecodeIntegrity::Unchecked;
    DecodeAssembly assembly = DecodeAssembly::Single;
    DecodeFidelity fidelity = DecodeFidelity::Exact;
    // A stable machine reason for a failed or truncated result, and its human text.
    QString reason;
    QString error;
    std::vector<DecodedField> fields;
};

QVariantMap encodeDecodedMessage( const DecodedMessage& message );
// Strict: an unknown version, state or status, a non-integer offset or width, a bad value, or a
// tree deeper or larger than the bounds above is refused, never guessed.
DataResult<DecodedMessage> decodeDecodedMessage( const QVariantMap& wire );

} // namespace cilogg::logformat
