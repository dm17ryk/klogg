// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// MD03c1 (issue #61): the legacy JSON preview decoding, characterized before it moved out of the
// widget file. Each case decodes one synthetic line with one synthetic preview definition and
// dumps every row of the result (its five columns, its value tooltip and its depth). The golden
// file was written from the QTreeWidgetItem tree the decoding built before the move (columns
// 0-4 and the column 1 tooltip); the moved decoding must reproduce it byte for byte. Every definition and line here is invented ("PKT" frames, made-up
// fields); none comes from a real device protocol.
#include "previewconfigparser.h"
#include "previewtree.h"

#include <QFile>
#include <algorithm>
#include <catch2/catch.hpp>

using namespace cilogg::logformat;

namespace {
constexpr auto Definitions = R"json(
{
  "version": 1,
  "blocks": [
    { "name": "body_A_01", "format": "fields",
      "fields": [ { "name": "word", "width": 3, "type": "string", "format": "string" } ] },
    { "name": "loop_block", "format": "block", "block": "loop_block" },
    { "name": "pair_block", "format": "match", "type": "string",
      "regex": "^(?<left>\\d+),(?<right>\\d+)$", "source": "capture", "capture": "args",
      "fields": [
        { "name": "left", "source": "capture", "capture": "left", "format": "dig" },
        { "name": "right", "source": "capture", "capture": "right", "format": "hex" }
      ] }
  ],
  "previews": [
    { "name": "Text", "regex": "^(?<line>.*)$", "bufferCapture": "line", "type": "string",
      "format": "fields",
      "fields": [ { "name": "text", "format": "string" } ] },

    { "name": "Hex frame", "regex": "^HEX:(?<p>[0-9A-Fa-f]*)$", "bufferCapture": "p",
      "type": "hexString", "format": "fields",
      "fields": [
        { "name": "magic", "width": 2, "format": "hex" },
        { "name": "len", "width": 1, "format": "dig" },
        { "name": "body", "width": "{len}", "format": "fields",
          "fields": [
            { "name": "a", "width": 1, "format": "dig" },
            { "name": "b", "width": 1, "format": "bin" },
            { "name": "rest", "format": "string" }
          ] },
        { "name": "tail", "format": "hex" }
      ] },

    { "name": "Little endian", "regex": "^LE:(?<p>[0-9A-F]+)$", "bufferCapture": "p",
      "type": "hexString", "format": "fields",
      "fields": [
        { "name": "big", "width": 2, "endianness": "big", "format": "dig" },
        { "name": "little", "width": 2, "endianness": "little", "format": "dig" },
        { "name": "dec", "width": 1, "format": "dec" }
      ] },

    { "name": "Captures", "regex": "^F (?<idx>\\d) V=(?<val>\\d+)(?: opt=(?<opt>\\w+))?$",
      "format": "fields",
      "fields": [
        { "name": "index", "source": "capture", "capture": "idx", "format": "dig" },
        { "name": "kind", "source": "capture", "capture": "val", "format": "enum",
          "enumMap": { "0": "OFF", "1": "ON", "0x5": "FIVE" } },
        { "name": "perms", "source": "capture", "capture": "val", "format": "flags",
          "flagMap": { "0x1": "READ", "0x2": "WRITE", "0x4": "EXEC" } },
        { "name": "bits", "source": "capture", "capture": "val", "type": "string",
          "format": "bitfield", "width": 8,
          "bitfieldMap": [
            { "name": "high", "width": 4, "format": "hex" },
            { "name": "low", "width": 4, "format": "dig" }
          ] },
        { "name": "optional", "source": "capture", "capture": "opt", "format": "string" },
        { "name": "by_index", "source": "capture", "capture": 1, "format": "string" },
        { "name": "word_kind", "source": "capture", "capture": "val", "type": "string",
          "format": "enum", "enumMap": { "7": "SEVEN" } }
      ] },

    { "name": "Wrapped", "regex": "^W:(?<hex>[0-9A-Za-z]*)$", "format": "fields",
      "fields": [
        { "name": "inner", "source": "capture", "capture": "hex", "type": "hexString",
          "format": "match", "regex": "^(?<hdr>PKT)(?<size>[0-9A-F]{2})(?<rest>.*)$",
          "bufferCapture": "rest",
          "fields": [
            { "name": "hdr", "source": "capture", "capture": "hdr", "format": "string" },
            { "name": "size", "source": "capture", "capture": "size", "type": "hexString",
              "format": "dig" },
            { "name": "data", "width": "{size}", "format": "string" },
            { "name": "after", "format": "string" }
          ] }
      ] },

    { "name": "Buffer match", "regex": "^M:(?<p>.*)$", "bufferCapture": "p", "format": "fields",
      "fields": [
        { "name": "skip", "width": 2, "format": "string" },
        { "name": "stage", "format": "match", "type": "string",
          "regex": "^(?<key>[a-z]+)=(?<number>\\d+)$",
          "fields": [
            { "name": "key", "source": "capture", "capture": "key", "format": "string" },
            { "name": "number", "source": "capture", "capture": "number", "format": "hex" }
          ] }
      ] },

    { "name": "Blocks", "regex": "^(?<p>.*)$", "bufferCapture": "p", "format": "fields",
      "fields": [
        { "name": "type", "width": 1, "type": "string", "format": "string" },
        { "name": "command", "width": 2, "type": "string", "format": "string" },
        { "name": "payload", "format": "block", "block": "body_{type}_{command}" },
        { "name": "unknown", "format": "block", "block": "body_{missing}" },
        { "name": "loop", "format": "block", "block": "loop_block" }
      ] },

    { "name": "Capture block", "regex": "^ARGS (?<args>.*)$", "format": "fields",
      "fields": [ { "name": "details", "source": "block", "block": "pair_block" } ] },

    { "name": "Expressions", "regex": "^E:(?<p>[0-9A-F]+)$", "bufferCapture": "p",
      "type": "hexString", "format": "fields",
      "fields": [
        { "name": "skip_count", "width": 1, "format": "dig" },
        { "name": "after_skip", "offset": "{skip_count}", "width": 1, "format": "hex" },
        { "name": "back", "offset": "{skip_count}-9", "width": 1, "format": "hex" },
        { "name": "needs_missing", "width": "{nowhere}", "format": "hex" },
        { "name": "negative_width", "width": "{skip_count}-9", "format": "hex" },
        { "name": "too_wide", "width": 64, "format": "hex" },
        { "name": "past_end", "offset": 64, "width": 1, "format": "hex" }
      ] },

    { "name": "Base64", "regex": "^B:(?<p>.*)$", "bufferCapture": "p", "format": "fields",
      "fields": [
        { "name": "size", "width": 2, "type": "hexString", "format": "dig" },
        { "name": "value", "width": "{size}", "type": "base64", "format": "fields",
          "fields": [
            { "name": "low", "width": 2, "type": "bytes", "endianness": "little",
              "format": "dig" },
            { "name": "text", "type": "string", "format": "string" }
          ] }
      ] },

    { "name": "Offset carrier", "regex": "^O:(?<p>[0-9A-F]+)$", "bufferCapture": "p",
      "type": "hexString", "offset": 2, "format": "fields",
      "fields": [ { "name": "rest", "format": "hex" } ] },

    { "name": "Many", "regex": "^(?<p>.*)$", "bufferCapture": "p", "format": "fields",
      "fields": [
        { "name": "f1", "width": 1, "format": "string" },
        { "name": "f2", "width": 1, "format": "string" },
        { "name": "group", "format": "fields",
          "fields": [
            { "name": "g1", "width": 1, "format": "string" },
            { "name": "g2", "width": 1, "format": "string" }
          ] },
        { "name": "f3", "width": 1, "format": "string" }
      ] }
  ]
}
)json";

struct Case {
    const char* preview;
    const char* line;
    int budget = 512;
};

// PKT03abcXY as hex: 504B54 3033 616263 5859.
const Case Cases[] = {
    { "Text", "plain text line" },
    { "Text", "" },
    { "Hex frame", "HEX:CAFE03010203FF" },
    { "Hex frame", "HEX:CAFE09AA" },
    { "Hex frame", "HEX:CAF" },
    { "Hex frame", "HEX:" },
    { "Hex frame", "HEX:zz" },
    { "Little endian", "LE:0102030405" },
    { "Captures", "F 1 V=5" },
    { "Captures", "F 2 V=9 opt=yes" },
    { "Captures", "F 3 V=7" },
    { "Wrapped", "W:504B5430336162635859" },
    { "Wrapped", "W:414243" },
    { "Wrapped", "W:5G" },
    { "Wrapped", "W:504B54" },
    { "Buffer match", "M:xxabc=42" },
    { "Buffer match", "M:xxABC" },
    { "Blocks", "A01HELLO" },
    { "Blocks", "B02" },
    { "Capture block", "ARGS 12,34" },
    { "Capture block", "ARGS nothing" },
    { "Expressions", "E:020102030405" },
    { "Base64", "B:08AQIDBGhp" },
    { "Base64", "B:04!!!!" },
    { "Offset carrier", "O:01020304" },
    { "Offset carrier", "O:01" },
    { "Many", "abcdef" },
    { "Many", "abcdef", 3 },
    { "Many", "abcdef", 0 },
};

// Backslashes, line breaks, other control characters and U+FFFD (bytes that are not UTF-8) are
// escaped so the golden file stays plain, reviewable text.
QString escaped( QString text )
{
    text.replace( "\\", "\\\\" ).replace( "\n", "\\n" ).replace( "\r", "\\r" );
    QString out;
    for ( const auto ch : text ) {
        const auto code = ch.unicode();
        if ( code < 0x20 || ( code >= 0x7f && code < 0xa0 ) || code == 0xfffd )
            out += "\\u" + QString::number( code, 16 ).toUpper().rightJustified( 4, '0' );
        else
            out += ch;
    }
    return out;
}

void dumpRows( const std::vector<DecodedField>& fields, int depth, QStringList& out )
{
    for ( const auto& field : fields ) {
        QStringList columns;
        for ( const auto& column : legacyPreviewColumns( field ) )
            columns << escaped( column );
        out << QString( depth * 2, ' ' ) + columns.join( " | " )
                   + " | tip: " + escaped( field.detail );
        dumpRows( field.children, depth + 1, out );
    }
}

QString dumpAll()
{
    const auto parsed = PreviewConfigParser().parseJson( QByteArray( Definitions ) );
    QStringList out;
    // Definitions the parser refuses are part of the characterization, not a test failure.
    for ( const auto& error : parsed.errors )
        out << "parse error: " + escaped( error );
    for ( const auto& testCase : Cases ) {
        out << QString( "== %1 | %2 | budget %3" )
                   .arg( testCase.preview, escaped( testCase.line ) )
                   .arg( testCase.budget );
        const auto preview = std::find_if(
            parsed.previews.cbegin(), parsed.previews.cend(),
            [ & ]( const PreviewDefinition& candidate ) {
                return candidate.name == QLatin1String( testCase.preview );
            } );
        if ( preview == parsed.previews.cend() ) {
            out << "missing definition";
            continue;
        }
        PreviewTreeBudget budget;
        budget.remaining = testCase.budget;
        const auto message = decodeLegacyPreview( QString::fromUtf8( testCase.line ), *preview,
                                                  parsed.blocks, &budget );
        if ( message.completeness == DecodeCompleteness::Failed ) {
            out << "error: " + escaped( message.error );
            continue;
        }
        // The result states its own truncation; it must agree with the budget.
        CHECK( ( message.completeness == DecodeCompleteness::Truncated ) == budget.limited );
        out << QString( "limited: %1" ).arg( budget.limited ? "true" : "false" );
        dumpRows( message.fields, 0, out );
    }
    return out.join( "\n" ) + "\n";
}

QString goldenPath()
{
    return QString::fromUtf8( PLUGIN_GOLDEN_DIR ) + "/legacy_preview_decode.txt";
}
} // namespace

TEST_CASE( "MD03c1 legacy JSON previews decode exactly as before the move",
           "[previewlegacy][MD03c]" )
{
    const auto actual = dumpAll();
    QFile golden( goldenPath() );
    // CILOGG_WRITE_GOLDEN=1 writes the golden file from the decoding being tested, then fails, so
    // a run that writes it can never pass.
    if ( qEnvironmentVariableIntValue( "CILOGG_WRITE_GOLDEN" ) == 1 ) {
        REQUIRE( golden.open( QIODevice::WriteOnly | QIODevice::Truncate ) );
        golden.write( actual.toUtf8() );
        golden.close();
        FAIL( "golden file written: " << goldenPath().toStdString() );
    }
    REQUIRE( golden.open( QIODevice::ReadOnly ) );
    const auto expectedLines = QString::fromUtf8( golden.readAll() ).split( '\n' );
    const auto actualLines = actual.split( '\n' );
    const auto common = std::min( expectedLines.size(), actualLines.size() );
    for ( qsizetype i = 0; i < common; ++i ) {
        INFO( "line " << ( i + 1 ) );
        REQUIRE( actualLines.at( i ).toStdString() == expectedLines.at( i ).toStdString() );
    }
    CHECK( actualLines.size() == expectedLines.size() );
}
