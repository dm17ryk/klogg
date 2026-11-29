/*
 * Copyright (C) 2009, 2010, 2012 Nicolas Bonnefon and other contributors
 *
 * This file is part of glogg.
 *
 * glogg is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * glogg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with glogg.  If not, see <http://www.gnu.org/licenses/>.
 */

/*
 * Copyright (C) 2016 -- 2019 Anton Filimonov and other contributors
 *
 * This file is part of klogg.
 *
 * klogg is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * klogg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with klogg.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef FILTEREDVIEW_H
#define FILTEREDVIEW_H

#include "abstractlogview.h"

#include "logfiltereddata.h"
#include "matchlabeler.h"

#include <atomic>
#include <cstddef>
#include <memory>

#include <QHash>
#include <QKeyEvent>

class QAction;

// Class implementing the filtered (bottom) view widget.
class FilteredView : public AbstractLogView {
    Q_OBJECT
public:
    FilteredView( LogFilteredData* newLogData, const QuickFindPattern* const quickFindPattern,
                  QWidget* parent = nullptr );
    ~FilteredView() override;

    QString pluginViewKind() const override
    {
        return QStringLiteral( "filtered" );
    }

    // What is visible in the view.
    using Visibility = LogFilteredData::Visibility;
    void setVisibility( Visibility visi );
    Visibility visibility() const;

    // Shows the text that selected each line in the "Matched by" column, and what matched it in
    // the cell's tooltip. A null or empty labeler leaves only the "mark" labels of marked lines.
    void setMatchLabeler( std::shared_ptr<const MatchLabeler> labeler );
    void setMatchedByColumnVisible( bool visible );
    bool isMatchedByColumnVisible() const
    {
        return matchedByVisible_;
    }
    // The "Matched by" text of the filtered line at `index`. Labels are computed in the
    // background: this is empty until the label of the line has arrived (asking queues it).
    QString matchedByText( LineNumber index ) const;
    // The tooltip of that cell: the filters and alternatives that matched, with their text.
    QString matchedByToolTip( LineNumber index ) const;

    // Width of the "Matched by" column in characters; 0 hides it. Unless the user chose a width,
    // the column fits the longest label shown since the search started, between the width of
    // "mark" and autoSizeLimitChars().
    int annotationColumnChars() const override;
    // The widest the column sizes itself: the width the search's alternatives suggest.
    int autoSizeLimitChars() const;
    // The width the user chose for the column, in characters, or 0 to size it to its labels.
    // It is a setting: every filtered view, in every tab, takes it (see refreshColumnWidths()).
    void setMatchedByColumnChars( int chars );
    int matchedByColumnChars() const;
    // Every open filtered view lays out its column again after the setting changed.
    static void refreshColumnWidths();

Q_SIGNALS:
    void matchedByColumnToggled( bool visible );
    // The user resized the column (0: it sizes itself to its labels again).
    void matchedByColumnResized( int chars );
    void clearResultsRequested();

protected:
    LogFilteredData::LineType lineType( LineNumber lineNumber ) const override;
    bool groupSeparatorBefore( LineNumber lineNumber ) const override;

    // Number of the filtered line relative to the unfiltered source
    LineNumber displayLineNumber( LineNumber lineNumber ) const override;
    LineNumber lineIndex( LineNumber lineNumber ) const override;
    LineNumber maxDisplayLineNumber() const override;

    QString lineAnnotation( LineNumber lineNumber, const QString& lineText ) const override;
    QString lineAnnotationToolTip( LineNumber lineNumber, const QString& lineText ) const override;

    bool isAnnotationColumnResizable() const override
    {
        return matchedByVisible_;
    }
    void resizeAnnotationColumn( int chars, bool finished ) override;
    void resetAnnotationColumnWidth() override;

    void doRegisterShortcuts() override;

private:
    // The narrowest the user can make the column.
    static constexpr int MinColumnChars = 4;
    static constexpr int MaxCachedAnnotations = 4096;
    // Labels being computed at once; more lines are asked for again on a later paint.
    static constexpr int MaxPendingAnnotations = 256;

    struct CachedAnnotation;
    // The label of a matched line that is not marked, or null: until it is computed (asking
    // queues it), and for marked lines, context lines or without a labeler.
    const CachedAnnotation* matchAnnotation( LineNumber lineNumber, const QString& lineText ) const;
    // Queues the label of a line on the labelling thread; storeAnnotation() receives it.
    void requestAnnotation( quint64 sourceLine, const QString& lineText,
                            std::size_t textHash ) const;
    void storeAnnotation( quint64 labelerGeneration, quint64 sourceLine, std::size_t textHash,
                          qsizetype textSize, const MatchLabeler::Annotation& annotation );

    LogFilteredData* logFilteredData_;
    std::shared_ptr<const MatchLabeler> matchLabeler_;
    // Changes with the labeler and when the view goes away: queued labels of an older labeler
    // are skipped and their late answers dropped.
    std::shared_ptr<std::atomic<quint64>> labelerGeneration_;
    bool matchedByVisible_ = true;
    // Width of the longest label stored since the labeler was set, in characters: a running
    // maximum, so sizing the column never scans the results.
    int longestLabelChars_ = 0;
    // The width under the mouse while the user drags the column's edge; 0 otherwise.
    int dragColumnChars_ = 0;
    // The column's width setting applies to this view: its layout and its context menu.
    void applyColumnWidthSetting();
    QAction* matchedByAction_ = nullptr;
    QAction* autoSizeAction_ = nullptr;
    QAction* clearResultsAction_ = nullptr;
    // Labels by source line number; reset with the labeler. A label belongs to the text it was
    // computed from, so a line rewritten in place (or still being written) is labelled again.
    struct CachedAnnotation {
        std::size_t textHash = 0;
        qsizetype textSize = 0;
        QString label;
        QString toolTip;
    };
    mutable QHash<quint64, CachedAnnotation> annotationCache_;
    // Lines whose label is being computed, with the hash of the text sent.
    mutable QHash<quint64, std::size_t> pendingAnnotations_;
};

#endif
