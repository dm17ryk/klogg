// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02: one selectable parsing profile ("format"), reused by tables, charts, time lookup, exports
// and automation. A published definition is an immutable value: an edit is a new revision.

#include "dataresult.h"
#include "fieldvalue.h"
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QVariantMap>
#include <optional>
#include <vector>

namespace cilogg::logformat {

constexpr int FormatProfileSchemaVersion = 1;

namespace ProfileLimits {
constexpr int MaxProfileBytes = 1024 * 1024; // one encoded profile
constexpr int MaxNameUnits = 256;
constexpr int MaxDescriptionUnits = 4096;
constexpr int MaxFields = 256; // the plan's per-event field ceiling
constexpr int MaxFieldIdUnits = 128;
constexpr int MaxPathUnits = 1024;
constexpr int MaxUnitUnits = 64;
constexpr int MaxSamples = 64;
constexpr int MaxSampleUnits = 64 * 1024;
constexpr int MaxFilenameHints = 16;
constexpr int MaxHintUnits = 256;
constexpr int MaxOriginUnits = 1024;
constexpr int MaxParserOptionBytes = 64 * 1024; // compact JSON of the parser options
constexpr int MaxRequiredKeys = 64;
constexpr int MaxPatternUnits = 64 * 1024;
} // namespace ProfileLimits

// Parsers themselves are F03. F02 fixes the kinds a profile can name; detection evaluates only
// kinds it can bound in-process (see formatrecognition.h).
enum class ParserKind { PlainText, Json, Regex, Logfmt, Delimited, Syslog, Xml };
// Where a definition came from (F02e loads each source and applies their precedence).
enum class ProfileSource { Builtin, Plugin, Imported, User };
// Multiline grouping is F04; version 1 profiles are one record per physical line.
enum class MultilineMode { SingleLine };

struct FieldDeclaration {
    QString fieldId; // stable, separate from the visible name
    QString name;
    QString path; // parser-specific locator (JSON member path, capture name, column)
    QString unit;
    FieldType type = FieldType::String;
};

// Roles name declared field IDs; an empty role is unset.
struct ProfileRoles {
    QString timestampField;
    QString severityField;
    QString bodyField;
};

// A sample line and whether the profile must accept it (checked by validate_format, F02b).
struct SampleAssertion {
    QString text;
    bool matches = true;
};

struct ProfileProvenance {
    ProfileSource source = ProfileSource::User;
    QString origin; // file, plugin ID or other non-secret description
};

struct LogFormatDefinition {
    QString id;           // lowercase UUID without braces
    quint64 revision = 0; // 0 until a registry publishes the definition
    QString name;
    QString description;
    ParserKind parser = ParserKind::PlainText;
    QVariantMap parserOptions;
    std::vector<FieldDeclaration> fields; // ordered
    ProfileRoles roles;
    MultilineMode multiline = MultilineMode::SingleLine;
    std::vector<SampleAssertion> samples;
    QStringList filenameHints; // case-insensitive globs (* and ?); a hint never selects a profile
    ProfileProvenance provenance;
};

QString parserKindName( ParserKind kind );
std::optional<ParserKind> parserKindFromName( QStringView name );
QString profileSourceName( ProfileSource source );
std::optional<ProfileSource> profileSourceFromName( QStringView name );
QString multilineModeName( MultilineMode mode );
std::optional<MultilineMode> multilineModeFromName( QStringView name );

// Checks every bound and cross-reference of a definition (IDs, field uniqueness and types, role
// targets, parser options). Errors carry the JSON path of the offending member as fieldId.
cilogg::DataStatus validateFormatDefinition( const LogFormatDefinition& definition );

// Case-insensitive glob match of a file name (not a path) against * and ?.
bool matchesFilenameHint( QStringView fileName, QStringView glob );

} // namespace cilogg::logformat
