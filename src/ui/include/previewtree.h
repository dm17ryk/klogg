// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "decoderresult.h"
#include "previewconfig.h"
#include <QByteArray>
#include <QStringList>
struct PreviewPreparedBuffer {
    bool ok = false;
    QByteArray bytes;
    int initialOffset = 0;
    int bufferBaseOffset = 0;
    int matchStart = 0;
    QString source;
    QString error;
    QString reason;
    QRegularExpressionMatch match;
};
PreviewPreparedBuffer preparePreviewInput( const QString& text, const QString& encoding );
PreviewPreparedBuffer preparePreviewBuffer( const QString& rawLine,
                                            const PreviewDefinition& definition,
                                            const QString& encodingOverride = {} );
struct PreviewTreeBudget {
    int remaining = 512;
    bool limited = false;
    bool take()
    {
        if ( remaining <= 0 ) {
            limited = true;
            return false;
        }
        --remaining;
        return true;
    }
};
// MD03c1: decodes one line with a legacy JSON preview definition, without any widget or GUI
// application. A line the definition cannot prepare (no match, bad carrier, bad initial offset)
// gives a Failed result with its reason and error text; a result cut off at the budget is
// Truncated. Offsets count from the start of the preview buffer (legacy_preview_buffer).
cilogg::logformat::DecodedMessage
decodeLegacyPreview( const QString& rawLine, const PreviewDefinition& definition,
                     const QMap<QString, PreviewFieldSpec>& blocks,
                     PreviewTreeBudget* budget = nullptr );
// The five legacy preview columns of one field: field, value, raw, offset, width.
QStringList legacyPreviewColumns( const cilogg::logformat::DecodedField& field );
