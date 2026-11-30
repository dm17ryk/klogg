// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "previewassembly.h"

#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

// Stream carriers for preview message assembly (previewassembly.h, issue #227): the parts that
// assemblePreviewMessage() and the text preview's target search share.

// The whole carrier scan of one assembly may take this long; the rest is left out
// (`assembly_time_limit`). Carriers are trusted configuration, but a regular expression that
// backtracks badly on some rows must not freeze a hover preview.
constexpr qint64 CarrierScanBudgetMs = 250;
// Rows longer than this (in characters) are never matched against a carrier's patterns.
constexpr int MaxCarrierRowChars = 64 * 1024;

struct CarrierScanResult {
    // The carriers' messages, in carrier order, then row order.
    QVector<PreviewAssembly> messages;
    // Why messages were left out: "message_count_limit" (a carrier had more than
    // `messageBudget` messages of its own; the next carriers still scan; refused requests and
    // streams cut off in their header are kept apart, up to `messageBudget` records) or
    // "assembly_time_limit" (the scan stopped); empty when every carrier scanned every row.
    QString limit;
};

// Scans `lines` (the physical rows from `firstPhysicalLine`) for the messages of the valid
// carriers among `carriers` (definitions failing the structural checks are skipped; the
// backtracking and zero-width checks of validAssemblyCarrier are left to the configuration).
CarrierScanResult scanAssemblyCarriers( const QStringList& lines, quint64 firstPhysicalLine,
                                        const QStringList& httpHosts, const QVariantList& carriers,
                                        int messageBudget );
