// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// MD02a: envelope extraction and explicit payload codecs for message decoding (issue #61).
//
// One log record gives at most one fragment: the payload of its envelope, decoded by the codec
// the profile names, with the exact origin of every byte. Nothing is guessed: payload whitespace
// and backslashes are kept, no line ending is appended, odd hex digits are not repaired and a
// separator is never a byte. A record that cannot be decoded exactly is reported as malformed,
// with the reason and the first offending UTF-16 unit, and gives no bytes.

#include "analysisjob.h"
#include "analysisprovenance.h"
#include "sourcelocation.h"

#include <QByteArray>
#include <QRegularExpression>
#include <QString>
#include <QUuid>

#include <optional>
#include <vector>

namespace cilogg::logformat {

enum class EnvelopeKind {
    // The whole record text is the payload.
    WholeRecord,
    // `dd/MM/yyyy HH:mm:ss.zzz [RX|TX] - payload`. The timestamp has no time zone (it stays
    // unknown) and the payload is everything after "- ", untrimmed.
    TimestampDirection,
};

enum class PayloadCodec {
    Literal, // the payload text's UTF-8 bytes
    Hex,     // byte pairs of hex digits, optionally with one declared separator between pairs
    Base64,  // RFC 4648 standard alphabet, padded, canonical, no whitespace
    Escapes, // UTF-8 text with \\ \xHH \r \n \t \0 escapes; any other escape is malformed
};

enum class FragmentDirection { Unknown, Rx, Tx };

struct ExtractionProfile {
    // Records longer than this (UTF-16 units) give no bytes (FragmentStatus::TooLong).
    static constexpr int MaxRecordChars = 1024 * 1024;

    EnvelopeKind envelope = EnvelopeKind::WholeRecord;
    PayloadCodec codec = PayloadCodec::Literal;
    // Hex only: the one character allowed between two byte pairs. A null QChar allows none.
    QChar hexSeparator;
    // The explicit rule for excluding a payload that is not part of the stream (a diagnostic
    // interleaved with the data, say): a payload it matches anywhere is excluded and reported
    // with `excludeName` as the reason. An empty or invalid pattern excludes nothing.
    QRegularExpression exclude;
    QString excludeName;
    // Part of the flow identity: fragments of different profile revisions never assemble together.
    quint64 revision = 0;
};

// A log timestamp exactly as written: no time zone or offset is assumed.
struct LogTimestamp {
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int millisecond = 0;
};

// Where one payload byte came from.
struct ByteOrigin {
    quint64 line = 0; // zero-based physical line
    // The UTF-16 units of the record's decoded text that encode the byte. An empty span marks a
    // byte the text does not hold: the record's line ending, at the end of its text.
    SourceSpan text;
    // The original file bytes of those units, when they are known exactly (UTF-8 records whose
    // provenance agrees with their text); otherwise unknown.
    std::optional<RawByteRange> fileBytes;
    // The same units also encode neighbouring bytes (a base64 group).
    bool shared = false;
};

enum class FragmentStatus {
    Payload,    // bytes were extracted (possibly zero of them)
    Excluded,   // the profile's exclusion rule matched the payload
    NoEnvelope, // the record is not in the profile's envelope
    Malformed,  // the envelope or the payload does not decode exactly
    TooLong,    // the record exceeds MaxRecordChars
};
QString fragmentStatusName( FragmentStatus status );
QString fragmentDirectionName( FragmentDirection direction );

struct ExtractedFragment {
    quint64 line = 0;
    // From the line's provenance; a null id and zero generation/revision without it.
    QUuid sourceId;
    quint64 generation = 0;
    quint64 revision = 0;
    bool provisional = false;
    quint64 profileRevision = 0;

    FragmentStatus status = FragmentStatus::NoEnvelope;
    // Excluded: the rule's name. Malformed: invalid_timestamp, odd_hex_digits, invalid_hex_digit,
    // invalid_hex_separator, invalid_base64, noncanonical_base64, unknown_escape, truncated_escape
    // or unencodable_text.
    QString reason;
    // Malformed payloads: the first offending UTF-16 unit of the record text.
    std::optional<qint64> errorAt;

    FragmentDirection direction = FragmentDirection::Unknown;
    std::optional<LogTimestamp> timestamp;
    // The payload text within the record (also set for excluded and malformed payloads).
    SourceSpan payloadText;
    QByteArray bytes;
    std::vector<ByteOrigin> origins; // one per byte of `bytes`
};

ExtractedFragment extractFragment( const AnalysisLine& line, const ExtractionProfile& profile );

} // namespace cilogg::logformat
