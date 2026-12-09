// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "messagereassembly.h"

#include <QStringList>
#include <QVariantMap>
#include <QVector>

struct PreviewAssembly {
    QString state = QStringLiteral( "unavailable" );
    QString reason;
    QString protocol;
    QString text;
    QString flow;
    QVector<quint64> physicalLines;
    qint64 expectedBytes = 0;
    qint64 receivedBytes = 0;
    int excludedPrefixRows = 0;
    // The built-in EHCI framing's assembled body with the origin of each byte (MD02a, issue
    // #61): the row and UTF-16 units in `lines` it came from. A byte for the line ending between
    // two rows has an empty text span at the end of the earlier row. Empty for stream carriers.
    cilogg::logformat::MappedBytes body;
    QVariantMap metadata() const;
};

// The protocol names assemblePreviewMessage can give a message: the keys protocol routes use.
QStringList assembledPreviewProtocols();
// The same, with the protocols of the valid stream carriers among `carriers`.
QStringList assembledPreviewProtocols( const QVariantList& carriers );

// The most stream carriers the preview decoder settings (and the packs together) hold.
constexpr int MaxAssemblyCarriers = 8;
// Whether `carrier` is a valid stream carrier definition (an `assemblyCarriers` item of the
// preview decoder settings, docs/workbench/tshark-preview.md): known keys only, every value a
// string, `name` 1-64 printable characters, `start` (named groups `writer` and `request`) and
// `writeMarker` (named group `writer`, never matching the empty string) compiling regular
// expressions of at most 512 characters, `protocol` a protocol route name, an optional
// `bodyPrefix` of at most 64 characters and an optional `trailer` regular expression.
bool validAssemblyCarrier( const QVariant& carrier );

// Whether a prepared assembly (PreviewAssembly::metadata) stops decoding: a recognized message
// (any assembled protocol) that is not complete. Its row alone would be a wrong input.
bool assemblyBlocksDecoding( const QVariantMap& assembly );

// The row where the first stream carrier message of `lines` starts its body (the first
// complete one, else the first with body rows), or -1. Text previews without a line use it.
int previewMessageStartRow( const QStringList& lines, const QStringList& httpHosts,
                            const QVariantList& carriers );

// A bounded physical-row snapshot of CP NET UART diagnostics, not a TCP decoder.
// An HTTP carrier needs a Host header. With a nonempty httpHosts list its value must match
// one entry (case-insensitive); an empty list accepts any host.
// `carriers` are stream carrier definitions (validAssemblyCarrier; invalid ones are skipped):
// a request started by a writer marker whose writes may share rows and continue on the next
// row, interleaved with other writers' rows. Their messages are searched after the fragment
// framing above.
PreviewAssembly assemblePreviewMessage( const QStringList& lines, int targetIndex,
                                        quint64 firstPhysicalLine = 0,
                                        const QStringList& httpHosts = {},
                                        const QVariantList& carriers = {} );
