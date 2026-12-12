/*
 * Copyright (C) 2009, 2010, 2011, 2012, 2013, 2014, 2015 Nicolas Bonnefon and other contributors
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

// This file implements the CrawlerWidget class.
// It is responsible for creating and managing the two views and all
// the UI elements.  It implements the connection between the UI elements.
// It also interacts with the sets of data (full and filtered).

#include "abstractlogview.h"
#include "active_screen.h"
#include "linetypes.h"
#include "log.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <exception>
#include <utility>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCompleter>
#include <QCoreApplication>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStringListModel>
#include <QTimer>
#include <QWidgetAction>
#include <qglobal.h>
#include <qobject.h>
#include <string>

#include "regularexpression.h"

#include "crawlerwidget.h"
#include "analysiscommands.h"

#include <QCryptographicHash>

#include "commander.h"
#include "configuration.h"
#include "dispatch_to.h"
#include "fontutils.h"
#include "infoline.h"
#include "quickfindpattern.h"
#include "savedsearches.h"
#include "searchbarlayout.h"
#include "shortcuts.h"
#include "startupprogress.h"

static constexpr char AnsiColorSequenceRegex[] = "\\x1B\\[([0-9]{1,4}((;|:)[0-9]{1,3})*)?[mK]";

namespace {
// Characters the search pattern box keeps room for in a narrow pane.
constexpr int SearchPatternMinimumChars = 16;
// Characters the visibility and predefined-filter combo boxes shrink to.
constexpr int ShrunkComboBoxChars = 2;
// A pane can be this many times narrower than the unfolded search bar needed.
constexpr int PaneWidthReduction = 2;

MatchMode matchModeFromString( const QString& value )
{
    const auto normalized = value.trimmed().toLower();
    if ( normalized == QStringLiteral( "whole_word" ) ) {
        return MatchMode::WholeWord;
    }
    if ( normalized == QStringLiteral( "whole_line" ) ) {
        return MatchMode::WholeLine;
    }
    return MatchMode::Contains;
}

QString matchModeToString( MatchMode mode )
{
    switch ( mode ) {
    case MatchMode::WholeWord:
        return QStringLiteral( "whole_word" );
    case MatchMode::WholeLine:
        return QStringLiteral( "whole_line" );
    case MatchMode::Contains:
    default:
        return QStringLiteral( "contains" );
    }
}
} // namespace

// Palette for error signaling (yellow background)
const QPalette CrawlerWidget::ErrorPalette( Qt::darkYellow );

// Implementation of the view context for the CrawlerWidget
class CrawlerWidgetContext : public ViewContextInterface {
public:
    // Construct from the stored string representation
    explicit CrawlerWidgetContext( const QString& string );
    // Construct from the value passsed
    CrawlerWidgetContext( QList<int> sizes, bool ignoreCase, bool autoRefresh, bool followFile,
                          bool useRegexp, bool inverseRegexp, bool useBooleanCombination,
                          MatchMode matchMode, SearchOptions searchOptions, QString searchPattern,
                          QList<LineNumber> markedLines, QVariant sourceFormat )
        : sizes_( std::move( sizes ) )
        , ignoreCase_( ignoreCase )
        , autoRefresh_( autoRefresh )
        , followFile_( followFile )
        , useRegexp_( useRegexp )
        , inverseRegexp_( inverseRegexp )
        , useBooleanCombination_( useBooleanCombination )
        , matchMode_( matchMode )
        , searchOptions_( std::move( searchOptions ) )
        , searchPattern_( std::move( searchPattern ) )
        , sourceFormat_( std::move( sourceFormat ) )
    {
        std::transform( markedLines.cbegin(), markedLines.cend(), std::back_inserter( marks_ ),
                        []( const auto& m ) { return m.get(); } );
    }

    // Implementation of the ViewContextInterface function
    QString toString() const override;

    // Access the Qt sizes array for the QSplitter
    QList<int> sizes() const
    {
        return sizes_;
    }

    bool ignoreCase() const
    {
        return ignoreCase_;
    }
    bool autoRefresh() const
    {
        return autoRefresh_;
    }
    bool followFile() const
    {
        return followFile_;
    }
    bool useRegexp() const
    {
        return useRegexp_;
    }
    bool inverseRegexp() const
    {
        return inverseRegexp_;
    }
    bool useBooleanCombination() const
    {
        return useBooleanCombination_;
    }

    MatchMode matchMode() const
    {
        return matchMode_;
    }

    const SearchOptions& searchOptions() const
    {
        return searchOptions_;
    }

    QList<LineNumber::UnderlyingType> marks() const
    {
        return marks_;
    }

    const QString& searchPattern() const
    {
        return searchPattern_;
    }

    // F02b2: the stored format choice ("FMT"), undecoded; invalid when there is none.
    const QVariant& sourceFormat() const
    {
        return sourceFormat_;
    }

private:
    void loadFromString( const QString& string );
    void loadFromJson( const QString& json );

private:
    QList<int> sizes_ = { 400, 100 };

    bool ignoreCase_ = false;
    bool autoRefresh_ = false;
    bool followFile_ = false;
    bool useRegexp_ = false;
    bool inverseRegexp_ = false;
    bool useBooleanCombination_ = false;
    MatchMode matchMode_ = MatchMode::Contains;
    SearchOptions searchOptions_;

    QList<LineNumber::UnderlyingType> marks_;
    QString searchPattern_;
    QVariant sourceFormat_;
};

// Constructor only does trivial construction. The real work is done once
// the data is attached.
CrawlerWidget::CrawlerWidget( QWidget* parent )
    : QSplitter( parent )
    , iconLoader_{ this }
{
    connect( qApp, &QApplication::focusChanged, this, [ this ]( QWidget*, QWidget* focused ) {
        for ( auto* candidate = focused; candidate && candidate != this; candidate = candidate->parentWidget() ) {
            if ( auto* view = qobject_cast<AbstractLogView*>( candidate ); view && isAncestorOf( view ) ) {
                lastAnalysisView_ = view;
                break;
            }
        }
    } );
    connect( this, &CrawlerWidget::analysisSourceClosing, qApp, []( const LogData* source ) {
        if ( auto* service = applicationAnalysisService( false ) ) {
            service->cancelSource( source );
        }
    } );
}

CrawlerWidget::~CrawlerWidget()
{
    Q_EMIT analysisSourceClosing( logData_.get() );
    QCoreApplication::removePostedEvents( this, QEvent::MetaCall );

    // Stop async producers before UI teardown.
    if ( logFilteredData_ ) {
        disconnect( logFilteredData_.get(), nullptr, this, nullptr );
        logFilteredData_->interruptSearch();
    }
    if ( logData_ ) {
        disconnect( logData_.get(), nullptr, this, nullptr );
        logData_->interruptLoading();
    }

    // Detach view references to filtered data first.
    if ( logMainView_ ) {
        QCoreApplication::removePostedEvents( logMainView_, QEvent::MetaCall );
        logMainView_->useNewFiltering( nullptr );
    }
    if ( filteredView_ ) {
        QCoreApplication::removePostedEvents( filteredView_, QEvent::MetaCall );
    }

    if ( tabbedFilteredView_ ) {
        QCoreApplication::removePostedEvents( tabbedFilteredView_, QEvent::MetaCall );
    }

    for ( const auto& filteredViewData : filteredViewsData_ ) {
        if ( filteredViewData.first ) {
            QCoreApplication::removePostedEvents( filteredViewData.first, QEvent::MetaCall );
        }
    }

    // Destroy views while backing data is still alive. This prevents
    // asynchronous UI events from touching dangling log data pointers
    // during QObject child teardown.
    if ( tabbedFilteredView_ ) {
        tabbedFilteredView_->setParent( nullptr );
        delete tabbedFilteredView_;
        tabbedFilteredView_ = nullptr;
        filteredView_ = nullptr;
    }

    if ( logMainView_ ) {
        logMainView_->setParent( nullptr );
        delete logMainView_;
        logMainView_ = nullptr;
    }
}

// The top line is first one on the main display
LineNumber CrawlerWidget::getTopLine() const
{
    return logMainView_->getTopLine();
}

std::optional<AnalysisRequest> CrawlerWidget::analysisRequest( const QString& scope, QString* error ) const
{
    const auto fail = [ error ]( const char* reason ) -> std::optional<AnalysisRequest> {
        if ( error ) *error = QLatin1String( reason );
        return {};
    };
    if ( !logData_ ) return fail( "source_not_found" );
    AnalysisRequest request;
    request.source = logData_;
    request.snapshot = logData_->sourceSnapshot();
    request.scope = scope;
    if ( !request.snapshot.available || !request.snapshot.isOpen() ) return fail( "source_not_ready" );
    if ( scope == "matches" ) {
        if ( !logFilteredData_ ) return fail( "search_not_completed" );
        const auto ranges = logFilteredData_->analysisMatchRanges( error );
        if ( !ranges ) return {};
        request.ranges = *ranges;
        request.scopeLimited = logFilteredData_->limitReached();
    }
    else if ( scope == "selection" ) {
        auto* view = lastAnalysisView_ ? lastAnalysisView_.data() : static_cast<AbstractLogView*>( logMainView_ );
        if ( !view ) return fail( "source_not_ready" );
        std::vector<std::pair<quint64, quint64>> selected;
        for ( const auto& range : view->selectedLineRanges() ) {
            if ( range.second.get() == 0 ) continue;
            if ( selected.size() >= 10000 ) return fail( "scope_limit" );
            selected.emplace_back( range.first.get(), range.first.get() + range.second.get() - 1 );
        }
        std::shared_ptr<LogFilteredData> filtered;
        if ( view != logMainView_ ) {
            const auto found = filteredViewsData_.find( qobject_cast<FilteredView*>( view ) );
            if ( found == filteredViewsData_.end() ) return fail( "invalid_scope" );
            filtered = found->second;
        }
        const auto ranges = freezeAnalysisRanges( selected, [ filtered ]( quint64 ordinal ) {
            return filtered ? static_cast<quint64>( filtered->getMatchingLineNumber( LineNumber{ ordinal } ).get() ) : ordinal;
        }, error );
        if ( !ranges ) return {};
        request.ranges = *ranges;
    }
    for ( const auto& range : request.ranges ) {
        if ( range.second >= request.snapshot.lineCount.get() ) return fail( "stale_scope" );
    }
    quint64 scopedRows = ( scope == "selection" || scope == "matches" ) ? 0 : request.snapshot.lineCount.get();
    for ( const auto& range : request.ranges ) scopedRows += range.second - range.first + 1;
    request.sourceDescription = { { "encoding", encodingText() },
        { "scopePhysicalLines", QVariant::fromValue( scopedRows ) }, { "scopeRangeCount", static_cast<int>( request.ranges.size() ) } };
    if ( scope == "matches" ) {
        request.sourceDescription[ "searchGeneration" ] = QString::number( logFilteredData_->searchGeneration() );
        request.sourceDescription[ "searchLimitReached" ] = logFilteredData_->limitReached();
        const auto maximum = logFilteredData_->currentSearchOptions().maxMatches;
        if ( maximum ) request.sourceDescription[ "searchMaxMatches" ] = QString::number( *maximum );
    }
    LOG_DEBUG << "Analysis scope request source=" << request.snapshot.sourceId
              << " generation=" << request.snapshot.generation << " scope=" << scope
              << " ranges=" << request.ranges.size() << " limited=" << request.scopeLimited;
    return request;
}

void CrawlerWidget::setSourceFormat( std::optional<cilogg::logformat::SourceFormatChoice> choice )
{
    sourceFormat_ = std::move( choice );
    if ( sourceFormat_ ) {
        LOG_INFO << "Source format chosen id=" << sourceFormat_->id
                 << " revision=" << sourceFormat_->revision;
    }
    else {
        LOG_INFO << "Source format cleared";
    }
}

QString CrawlerWidget::getSelectedText() const
{
    if ( filteredView_->hasFocus() )
        return filteredView_->getSelectedText();
    else
        return logMainView_->getSelectedText();
}

bool CrawlerWidget::isPartialSelection() const
{
    if ( filteredView_->hasFocus() )
        return filteredView_->isPartialSelection();
    else
        return logMainView_->isPartialSelection();
}

void CrawlerWidget::selectAll()
{
    activeView()->selectAll();
}

std::optional<int> CrawlerWidget::encodingMib() const
{
    return encodingMib_;
}

bool CrawlerWidget::isFollowEnabled() const
{
    return logMainView_->isFollowEnabled();
}

bool CrawlerWidget::isTextWrapEnabled() const
{
    return logMainView_->isTextWrapEnabled();
}

bool CrawlerWidget::isStartupPreparationPending() const
{
    return loadingInProgress_ || restoreSearchPending_ || startupFilterSearchInProgress_;
}

bool CrawlerWidget::isLoadingInProgress() const
{
    return loadingInProgress_;
}

bool CrawlerWidget::isSearchInProgress() const
{
    return startupFilterSearchInProgress_;
}

QString CrawlerWidget::searchText() const
{
    return searchLineEdit_ != nullptr ? searchLineEdit_->currentText() : QString{};
}

int CrawlerWidget::matchCount() const
{
    return static_cast<int>( nbMatches_.get() );
}

LineNumber CrawlerWidget::currentLineNumber() const
{
    return currentLineNumber_;
}

LineColumn CrawlerWidget::currentColumnNumber() const
{
    return currentColumnNumber_;
}

QVariantMap CrawlerWidget::visibleLineRange() const
{
    return visibleLineRangeForView( activeView() );
}

QVariantMap CrawlerWidget::mainVisibleLineRange() const
{
    return visibleLineRangeForView( logMainView_ );
}

QVariantMap CrawlerWidget::filteredVisibleLineRange() const
{
    return visibleLineRangeForView( filteredView_ );
}

QString CrawlerWidget::focusedViewObjectName() const
{
    const auto* view = activeView();
    return view != nullptr ? view->objectName() : QString{};
}

QVariantMap CrawlerWidget::visibleLineRangeForView( const AbstractLogView* view ) const
{
    QVariantMap range;
    if ( view == nullptr ) {
        range.insert( QStringLiteral( "start" ), QVariant{} );
        range.insert( QStringLiteral( "end" ), QVariant{} );
        return range;
    }

    range.insert( QStringLiteral( "start" ),
                  static_cast<qulonglong>( view->visibleLineStart().get() + 1 ) );
    range.insert( QStringLiteral( "end" ),
                  static_cast<qulonglong>( view->visibleLineEnd().get() + 1 ) );
    return range;
}

QString CrawlerWidget::lastErrorText() const
{
    return lastSearchErrorText_;
}

QString CrawlerWidget::searchStatusText() const
{
    return searchInfoLine_ != nullptr ? searchInfoLine_->text() : QString{};
}

bool CrawlerWidget::isRegexEnabled() const
{
    return useRegexpButton_ != nullptr && useRegexpButton_->isChecked();
}

bool CrawlerWidget::isCaseSensitiveSearchEnabled() const
{
    return matchCaseButton_ != nullptr && matchCaseButton_->isChecked();
}

bool CrawlerWidget::isInverseSearchEnabled() const
{
    return inverseButton_ != nullptr && inverseButton_->isChecked();
}

bool CrawlerWidget::isBooleanSearchEnabled() const
{
    return booleanButton_ != nullptr && booleanButton_->isChecked();
}

bool CrawlerWidget::isAutoRefreshSearchEnabled() const
{
    return searchRefreshButton_ != nullptr && searchRefreshButton_->isChecked();
}

bool CrawlerWidget::isKeepSearchResultsEnabled() const
{
    return keepSearchResultsButton_ != nullptr && keepSearchResultsButton_->isChecked();
}

void CrawlerWidget::reloadPredefinedFilters()
{
    const auto before = predefinedFilters_->filters();
    predefinedFilters_->populatePredefinedFilters();
    const auto after = predefinedFilters_->filters();
    const auto same = []( const PredefinedFilter& left, const PredefinedFilter& right ) {
        return left.id == right.id && left.name == right.name && left.pattern == right.pattern
               && left.useRegex == right.useRegex;
    };
    // Any settings change reloads the list; labels are rebuilt only when a filter changed.
    if ( before.size() != after.size()
         || !std::equal( before.cbegin(), before.cend(), after.cbegin(), same ) ) {
        refreshMatchLabelers();
    }
}

void CrawlerWidget::refreshMatchLabelers()
{
    const auto knownFilters = predefinedFilters_->filters();
    // The ticked filters, by ID, with their current names. A filter that is gone, or whose
    // pattern changed, no longer describes the search: the selection is dropped and the search's
    // terms are matched to the filters by pattern instead.
    const auto refresh = [ &knownFilters ]( PredefinedFilterSelection& selection ) {
        QList<PredefinedFilter> current;
        for ( const auto& ticked : selection.filters ) {
            // A search-history entry run through Commander has no ID: it is not a predefined
            // filter, and changing the filters does not change it.
            if ( ticked.id.isEmpty() ) {
                current.append( ticked );
                continue;
            }
            const auto now = std::find_if(
                knownFilters.cbegin(), knownFilters.cend(),
                [ &ticked ]( const PredefinedFilter& filter ) { return filter.id == ticked.id; } );
            if ( now == knownFilters.cend() || now->pattern != ticked.pattern
                 || now->useRegex != ticked.useRegex ) {
                return false;
            }
            current.append( *now );
        }
        selection.filters = current;
        return true;
    };
    if ( !refresh( pendingFilterSelection_ ) ) {
        pendingFilterSelection_ = {};
    }
    int relabelled = 0;
    for ( const auto& [ filteredView, filteredData ] : filteredViewsData_ ) {
        if ( !filteredData || !filteredData->hasCurrentRegexp() ) {
            continue;
        }
        QList<PredefinedFilter> filters;
        const auto selection = viewFilterSelections_.find( filteredView );
        if ( selection != viewFilterSelections_.end() ) {
            if ( refresh( selection->second ) ) {
                filters = selection->second.filters;
            }
            else {
                viewFilterSelections_.erase( selection );
            }
        }
        filteredView->setMatchLabeler( std::make_shared<const MatchLabeler>(
            MatchLabeler::fromSearch( filteredData->currentRegexp(), filters, knownFilters ) ) );
        ++relabelled;
    }
    LOG_DEBUG << "Matched-by labels rebuilt after the predefined filters changed: views="
              << relabelled << ", known filters=" << knownFilters.size();
}

QString CrawlerWidget::encodingText() const
{
    return encodingText_;
}

// Return a pointer to the view in which we should do the QuickFind
SearchableWidgetInterface* CrawlerWidget::doGetActiveSearchable() const
{
    return activeView();
}

// Return all the searchable widgets (views)
std::vector<QObject*> CrawlerWidget::doGetAllSearchables() const
{
    std::vector<QObject*> searchables = { logMainView_, filteredView_ };

    return searchables;
}

// Update the state of the parent
void CrawlerWidget::doSendAllStateSignals()
{
    Q_EMIT newSelection( currentLineNumber_, 0_lcount, 0_lcol, 0_length );
    if ( !loadingInProgress_ )
        Q_EMIT loadingFinished( LoadingStatus::Successful );
}

void CrawlerWidget::changeEvent( QEvent* event )
{
    if ( event->type() == QEvent::StyleChange ) {
        dispatchToObject(
            [ this ] {
                loadIcons();
                searchInfoLineDefaultPalette_ = this->palette();
            },
            this );
    }

    QWidget::changeEvent( event );
}

//
// Public Q_SLOTS:
//

void CrawlerWidget::stopLoading()
{
    logFilteredData_->interruptSearch();
    logData_->interruptLoading();
}

void CrawlerWidget::reload()
{
    searchState_.resetState();
    startupFilterSearchInProgress_ = false;
    constexpr auto DropCache = true;
    logFilteredData_->clearSearch( DropCache );
    logFilteredData_->clearMarks();
    filteredView_->updateData();
    printSearchInfoMessage();

    logData_->reload();

    // A reload is considered as a first load,
    // this is to prevent the "new data" icon to be triggered.
    firstLoadDone_ = false;
}

void CrawlerWidget::setEncoding( std::optional<int> mib )
{
    encodingMib_ = std::move( mib );
    updateEncoding();

    update();
}

void CrawlerWidget::focusSearchEdit()
{
    searchLineEdit_->setFocus( Qt::ShortcutFocusReason );
}

QVariantList CrawlerWidget::commanderFilters() const
{
    QVariantList filters;
    const auto history = savedSearches_->recentSearches();
    filters.reserve( history.size() );

    const auto currentFilter = searchLineEdit_->currentText();
    for ( int filterIndex = 0; filterIndex < history.size(); ++filterIndex ) {
        const auto& filterString = history.at( filterIndex );
        QVariantMap filterInfo;
        filterInfo.insert( QStringLiteral( "filterId" ),
                           QString::fromLatin1( QCryptographicHash::hash( filterString.toUtf8(),
                                                                          QCryptographicHash::Sha1 )
                                                    .toHex() ) );
        filterInfo.insert( QStringLiteral( "filterIndex" ), filterIndex );
        filterInfo.insert( QStringLiteral( "filterString" ), filterString );
        filterInfo.insert( QStringLiteral( "selected" ), filterString == currentFilter );
        filters.push_back( filterInfo );
    }

    return filters;
}

QVariantList CrawlerWidget::commanderPredefinedFilters() const
{
    return predefinedFilters_->commanderFilters();
}

std::optional<PredefinedFilter> CrawlerWidget::commanderFilterById( const QString& filterId ) const
{
    if ( filterId.isEmpty() ) {
        return std::nullopt;
    }

    const auto history = savedSearches_->recentSearches();
    for ( int filterIndex = 0; filterIndex < history.size(); ++filterIndex ) {
        const auto& filterString = history.at( filterIndex );
        const auto computedId = QString::fromLatin1(
            QCryptographicHash::hash( filterString.toUtf8(), QCryptographicHash::Sha1 ).toHex() );
        if ( computedId == filterId ) {
            return PredefinedFilter{ QString{}, filterString, filterString, false };
        }
    }

    return std::nullopt;
}

std::optional<PredefinedFilter> CrawlerWidget::commanderFilterByIndex( int filterIndex ) const
{
    const auto history = savedSearches_->recentSearches();
    if ( filterIndex < 0 || filterIndex >= history.size() ) {
        return std::nullopt;
    }

    const auto& filterString = history.at( filterIndex );
    return PredefinedFilter{ QString{}, filterString, filterString, false };
}

std::optional<PredefinedFilter>
CrawlerWidget::commanderPredefinedFilterById( const QString& filterId ) const
{
    return predefinedFilters_->commanderFilterById( filterId );
}

std::optional<PredefinedFilter>
CrawlerWidget::commanderPredefinedFilterByIndex( int filterIndex ) const
{
    return predefinedFilters_->commanderFilterByIndex( filterIndex );
}

void CrawlerWidget::applyCommanderSearchPattern( const QString& searchPattern,
                                                 const CommanderRequest& request )
{
    applyCommanderSearchOptions( request );
    setSearchPattern( searchPattern, false );

    if ( request.runSearch ) {
        startNewSearch();
    }

    if ( request.rearmAutoRefresh ) {
        if ( searchRefreshButton_->isChecked() ) {
            searchRefreshButton_->setChecked( false );
        }
        searchRefreshButton_->setChecked( true );
    }
}

void CrawlerWidget::applyCommanderPredefinedFilter( const PredefinedFilter& filter,
                                                    const CommanderRequest& request )
{
    QString searchPattern;
    combinePatterns( searchPattern, escapeSearchPattern( filter.pattern, filter.useRegex ) );
    // The "Matched by" column names the filter, as when it is picked from the filter list.
    pendingFilterSelection_
        = PredefinedFilterSelection{ QList<PredefinedFilter>{ filter }, searchPattern };
    LOG_DEBUG << "Commander predefined filter selected for the next search: " << filter.name;
    applyCommanderSearchPattern( searchPattern, request );
}

void CrawlerWidget::applyCommanderAutomationSearch( const CommanderRequest& request )
{
    applyCommanderSearchOptions( request );
    matchCaseButton_->setChecked( request.searchCaseSensitive );
    useRegexpButton_->setChecked( request.searchUseRegex );
    inverseButton_->setChecked( request.searchInverseMatch );
    booleanButton_->setChecked( request.searchUseBoolean );
    searchRefreshButton_->setChecked( request.searchAutoRefresh );
    keepSearchResultsButton_->setChecked( request.searchKeepResults );
    lastSearchErrorText_.clear();
    setSearchPattern( request.searchText, false );
    startNewSearch();
}

CommanderRequest CrawlerWidget::currentSearchRequest() const
{
    CommanderRequest request;
    request.action = CommanderAction::Search;
    request.searchText = searchLineEdit_->currentText();
    request.searchCaseSensitive = matchCaseButton_->isChecked();
    request.searchUseRegex = useRegexpButton_->isChecked();
    request.searchInverseMatch = inverseButton_->isChecked();
    request.searchUseBoolean = booleanButton_->isChecked();
    request.searchAutoRefresh = searchRefreshButton_->isChecked();
    request.searchKeepResults = keepSearchResultsButton_->isChecked();
    const auto options = currentSearchOptions();
    request.beforeContext = options.contextBefore;
    request.afterContext = options.contextAfter;
    request.maxMatches = options.maxMatches;
    request.matchMode = QString::fromLatin1( matchModeName( currentMatchMode() ) );
    return request;
}

void CrawlerWidget::showSearchSummary( const QString& text, const QString& details )
{
    searchInfoLine_->setPalette( searchInfoLineDefaultPalette_ );
    searchInfoLine_->setText( text );
    searchInfoLine_->setToolTip( details );
    searchInfoLine_->show();
}

void CrawlerWidget::applyCommanderSearchOptions( const CommanderRequest& request )
{
    const auto clampForGui = []( uint64_t value ) {
        return static_cast<int>( std::min<uint64_t>( value, std::numeric_limits<int>::max() ) );
    };

    const QSignalBlocker beforeBlocker( beforeContextSpinBox_ );
    const QSignalBlocker afterBlocker( afterContextSpinBox_ );
    const QSignalBlocker linkBlocker( linkContextCheckBox_ );
    const QSignalBlocker maximumEnabledBlocker( maxMatchesCheckBox_ );
    const QSignalBlocker maximumValueBlocker( maxMatchesSpinBox_ );
    const QSignalBlocker modeBlocker( matchModeComboBox_ );

    beforeContextSpinBox_->setValue( clampForGui( request.beforeContext ) );
    afterContextSpinBox_->setValue( clampForGui( request.afterContext ) );
    linkContextCheckBox_->setChecked( request.beforeContext == request.afterContext );
    maxMatchesCheckBox_->setChecked( request.maxMatches.has_value() );
    maxMatchesSpinBox_->setEnabled( request.maxMatches.has_value() );
    if ( request.maxMatches ) {
        maxMatchesSpinBox_->setValue( clampForGui( *request.maxMatches ) );
    }

    const auto requestedMode = matchModeFromString( request.matchMode );
    const auto modeIndex = matchModeComboBox_->findData( static_cast<int>( requestedMode ) );
    if ( modeIndex >= 0 ) {
        matchModeComboBox_->setCurrentIndex( modeIndex );
    }
    updateMatchModeCompatibility();
    resetStateOnSearchPatternChanges();
}

void CrawlerWidget::goToLine()
{
    bool isLineSelected = true;
    auto newLine = QInputDialog::getText( this, "Jump to line", "Line number" )
                       .toULongLong( &isLineSelected );

    if ( isLineSelected ) {
        if ( newLine == 0 ) {
            newLine = 1;
        }

        const auto selectedLine
            = LineNumber( static_cast<LineNumber::UnderlyingType>( newLine - 1 ) );
        filteredView_->trySelectLine( logFilteredData_->getLineIndexNumber( selectedLine ) );
        logMainView_->trySelectLine( selectedLine );
    }
}

//
// Protected functions
//
void CrawlerWidget::setTerminalView( QWidget* view )
{
    if ( terminalView_ == view || logMainView_ == nullptr ) {
        return;
    }
    // The terminal takes the log view's own slot, so the splitter keeps the same children (and
    // saved splitter sizes keep their meaning). The log view waits as a hidden child of the
    // terminal view and comes back to the same slot.
    QWidget* const previous = terminalView_;
    terminalView_ = view;
    if ( view != nullptr ) {
        const auto at = indexOf( previous != nullptr ? previous : logMainView_ );
        replaceWidget( at, view );
        logMainView_->setParent( view );
        logMainView_->hide();
        // A parked log view hands focus to the terminal that took its place: code that focuses
        // the log (first load, Escape, window activation) must not take keys from an armed screen.
        logMainView_->setFocusProxy( view );
        view->show();
    }
    else {
        const auto at = indexOf( previous );
        logMainView_->setFocusProxy( nullptr );
        logMainView_->setParent( nullptr );
        replaceWidget( at, logMainView_ );
        logMainView_->show();
    }
    if ( previous != nullptr ) {
        previous->hide();
        previous->deleteLater();
    }
}

void CrawlerWidget::doSetData( std::shared_ptr<LogData> logData,
                               std::shared_ptr<LogFilteredData> filteredData )
{
    logData_ = std::move( logData );
    logFilteredData_ = std::move( filteredData );
}

void CrawlerWidget::doSetQuickFindPattern( std::shared_ptr<QuickFindPattern> qfp )
{
    quickFindPattern_ = std::move( qfp );
}

void CrawlerWidget::doSetSavedSearches( SavedSearches* saved_searches )
{
    savedSearches_ = saved_searches;

    // We do setup now, assuming doSetData has been called before
    // us, that's not great really...
    setup();
}

void CrawlerWidget::setViewContextLazy( const QString& viewContext )
{
    applyViewContext( viewContext, true );
}

void CrawlerWidget::doSetViewContext( const QString& view_context )
{
    applyViewContext( view_context, false );
}

void CrawlerWidget::applyViewContext( const QString& view_context, bool lazySearchRestore )
{
    LOG_DEBUG << "CrawlerWidget::doSetViewContext: " << view_context.toLocal8Bit().data();

    try {
        const auto context = CrawlerWidgetContext{ view_context };

        const auto restoredSizes = context.sizes();
        if ( restoredSizes.size() >= 2 ) {
            setSizes( restoredSizes );
        }

        {
            // Avoid emitting a chain of restore-time signals that can trigger
            // immediate expensive searches before the UI is fully restored.
            const QSignalBlocker searchLineBlocker( searchLineEdit_->lineEdit() );
            const QSignalBlocker matchCaseBlocker( matchCaseButton_ );
            const QSignalBlocker regexBlocker( useRegexpButton_ );
            const QSignalBlocker inverseBlocker( inverseButton_ );
            const QSignalBlocker booleanBlocker( booleanButton_ );
            const QSignalBlocker refreshBlocker( searchRefreshButton_ );
            const QSignalBlocker beforeContextBlocker( beforeContextSpinBox_ );
            const QSignalBlocker afterContextBlocker( afterContextSpinBox_ );
            const QSignalBlocker linkContextBlocker( linkContextCheckBox_ );
            const QSignalBlocker matchModeBlocker( matchModeComboBox_ );
            const QSignalBlocker maxMatchesCheckBlocker( maxMatchesCheckBox_ );
            const QSignalBlocker maxMatchesValueBlocker( maxMatchesSpinBox_ );

            searchLineEdit_->setEditText( context.searchPattern() );
            matchCaseButton_->setChecked( !context.ignoreCase() );
            useRegexpButton_->setChecked( context.useRegexp() );
            inverseButton_->setChecked( context.inverseRegexp() );
            booleanButton_->setChecked( context.useBooleanCombination() );
            searchRefreshButton_->setChecked( context.autoRefresh() );
            beforeContextSpinBox_->setValue( static_cast<int>( std::min<uint64_t>(
                context.searchOptions().contextBefore, std::numeric_limits<int>::max() ) ) );
            afterContextSpinBox_->setValue( static_cast<int>( std::min<uint64_t>(
                context.searchOptions().contextAfter, std::numeric_limits<int>::max() ) ) );
            linkContextCheckBox_->setChecked( context.searchOptions().contextBefore
                                              == context.searchOptions().contextAfter );
            const auto modeIndex
                = matchModeComboBox_->findData( static_cast<int>( context.matchMode() ) );
            matchModeComboBox_->setCurrentIndex( std::max( 0, modeIndex ) );
            maxMatchesCheckBox_->setChecked( context.searchOptions().maxMatches.has_value() );
            maxMatchesSpinBox_->setEnabled( context.searchOptions().maxMatches.has_value() );
            if ( context.searchOptions().maxMatches ) {
                maxMatchesSpinBox_->setValue( static_cast<int>( std::min<uint64_t>(
                    *context.searchOptions().maxMatches, std::numeric_limits<int>::max() ) ) );
            }
        }

        // Keep search state in sync with restored controls without forcing an
        // immediate compile on the GUI thread during startup.
        searchState_.setAutorefresh( context.autoRefresh() );
        matchCaseChangedHandler( !context.ignoreCase() );
        booleanCombiningChangedHandler( context.useBooleanCombination() );
        useRegexpChangeHandler( context.useRegexp() );
        updateMatchModeCompatibility();
        updatePredefinedFiltersWidget();

        const auto& config = Configuration::get();
        logMainView_->followSet( context.followFile() && config.anyFileWatchEnabled() );

        // A damaged or foreign entry decodes to no choice: it never selects a profile.
        sourceFormat_ = cilogg::logformat::decodeSourceFormatChoice( context.sourceFormat() );

        const auto savedMarks = context.marks();
        std::transform( savedMarks.cbegin(), savedMarks.cend(),
                        std::back_inserter( savedMarkedLines_ ),
                        []( const auto& l ) { return LineNumber( l ); } );

        restoreSearchPending_ = context.autoRefresh() && !context.searchPattern().isEmpty();
        lazyRestoreSearchPending_ = lazySearchRestore && restoreSearchPending_;
        if ( restoreSearchPending_ && !loadingInProgress_ ) {
            restorePendingSearchExpression( lazyRestoreSearchPending_ );
        }
    } catch ( const std::exception& e ) {
        LOG_ERROR << "Failed to restore crawler view context: " << e.what();
    } catch ( ... ) {
        LOG_ERROR << "Failed to restore crawler view context";
    }
}

std::shared_ptr<const ViewContextInterface> CrawlerWidget::doGetViewContext() const
{
    auto context = std::make_shared<const CrawlerWidgetContext>(
        sizes(), ( !matchCaseButton_->isChecked() ), searchRefreshButton_->isChecked(),
        logMainView_->isFollowEnabled(), useRegexpButton_->isChecked(), inverseButton_->isChecked(),
        booleanButton_->isChecked(), currentMatchMode(), currentSearchOptions(),
        searchLineEdit_->currentText(), logFilteredData_->getMarks(),
        sourceFormat_ ? QVariant( cilogg::logformat::encodeSourceFormatChoice( *sourceFormat_ ) )
                      : QVariant() );

    return static_cast<std::shared_ptr<const ViewContextInterface>>( context );
}

//
// Q_SLOTS:
//

void CrawlerWidget::startSearchFromSearchLine()
{
    // Only searches the user starts from the search line follow its "All Tabs" option;
    // Commander and filter requests search their own tab.
    if ( searchAllTabsButton_ != nullptr && searchAllTabsButton_->isChecked() ) {
        // The window runs it in every open tab, this one included (U15b).
        LOG_DEBUG << "Search in all open tabs requested from the search line";
        Q_EMIT searchAllTabsRequested( currentSearchRequest() );
        return;
    }
    startNewSearch();
}

void CrawlerWidget::startNewSearch()
{
    lastSearchErrorText_.clear();
    if ( keepSearchResultsButton_->isChecked() ) {
        keepSearchResultsButton_->setChecked( false );

        logFilteredData_->interruptSearch();
        logFilteredData_ = logData_->getNewFilteredData();

        filteredView_ = new FilteredView( logFilteredData_.get(), quickFindPattern_.get() );
        filteredViewsData_[ filteredView_ ] = logFilteredData_;

        connectAllFilteredViewSlots( filteredView_ );

        auto index = tabbedFilteredView_->addTab( filteredView_, "" );
        tabbedFilteredView_->setCurrentIndex( index );

        connect( logFilteredData_.get(), &LogFilteredData::searchProgressed, this,
                 &CrawlerWidget::updateFilteredView, Qt::QueuedConnection );
        connect( logFilteredData_.get(), &LogFilteredData::searchFailed, this,
                 &CrawlerWidget::searchFailedHandler, Qt::QueuedConnection );

        logMainView_->useNewFiltering( logFilteredData_.get() );

        applyConfiguration();
    }

    tabbedFilteredView_->setTabText( tabbedFilteredView_->currentIndex(),
                                     "Find \"" + searchLineEdit_->currentText() + "\"" );

    // Record the search line in the recent list
    // (reload the list first in case another glogg changed it)
    const auto& searches = SavedSearches::getSynced();
    savedSearches_->addRecent( searchLineEdit_->currentText() );
    searches.save();

    // Update the SearchLine (history)
    updateSearchCombo();
    // Call the private function to do the search
    replaceCurrentSearch( searchLineEdit_->currentText(), true, true );
}

void CrawlerWidget::updatePredefinedFiltersWidget()
{
    predefinedFilters_->updateSearchPattern( searchLineEdit_->currentText(),
                                             booleanButton_->isChecked() );
}

void CrawlerWidget::stopSearch()
{
    logFilteredData_->interruptSearch();
    startupFilterSearchInProgress_ = false;
    searchState_.stopSearch();
    printSearchInfoMessage();
}

void CrawlerWidget::searchFailedHandler( const QString& errorMessage )
{
    showSearchExpressionError( errorMessage );
}

void CrawlerWidget::clearSearchHistory()
{
    // Clear line
    searchLineEdit_->clear();

    // Sync and clear saved searches
    auto& searches = SavedSearches::getSynced();
    savedSearches_->clear();
    searches.save();

    searchLineCompleter_->setModel( new QStringListModel( {}, searchLineCompleter_ ) );
}

void CrawlerWidget::editSearchHistory()
{
    // Sync and clear saved searches
    auto& searches = SavedSearches::getSynced();

    auto history = savedSearches_->recentSearches().join( QChar::LineFeed );
    bool ok;
    QString newHistory = QInputDialog::getMultiLineText( this, tr( "klogg" ),
                                                         tr( "Search history:" ), history, &ok );

    if ( ok ) {
        savedSearches_->clear();
#if QT_VERSION >= QT_VERSION_CHECK( 5, 15, 0 )
        auto items = newHistory.split( QChar::LineFeed, Qt::SkipEmptyParts );
#else
        auto items = newHistory.split( QChar::LineFeed, QString::SkipEmptyParts );
#endif
        std::for_each( items.rbegin(), items.rend(), [ this ]( const auto& item ) {
            savedSearches_->addRecent( item );
            LOG_INFO << item;
        } );
    }
    searches.save();

    updateSearchCombo();
}

void CrawlerWidget::saveAsPredefinedFilter()
{
    const auto currentText = searchLineEdit_->currentText();

    Q_EMIT saveCurrentSearchAsPredefinedFilter( currentText );
}

void CrawlerWidget::showSearchContextMenu()
{
    if ( searchLineContextMenu_ )
        searchLineContextMenu_->exec( QCursor::pos( activeScreen( this ) ) );
}

// When receiving the 'newDataAvailable' signal from LogFilteredData
void CrawlerWidget::updateFilteredView( LinesCount nbMatches, int progress,
                                        LineNumber initialPosition )
{
    LOG_DEBUG << "updateFilteredView received.";

    if ( pendingClearMarkers_.find( sender() ) != pendingClearMarkers_.end() ) {
        // Queued before Clear Results: it counts the matches that were just forgotten.
        LOG_DEBUG << "Ignoring search progress " << progress << "% (" << nbMatches
                  << " matches) queued before the results were cleared";
        return;
    }

    searchInfoLine_->show();

    if ( progress == 100 ) {
        // Searching done
        printSearchInfoMessage( nbMatches );
        searchInfoLine_->hideGauge();
        // De-activate the stop button
        stopButton_->setEnabled( false );
        stopButton_->hide();
        searchButton_->show();
        clearButton_->show();
    }
    else {
        if ( StartupProgress::isActive() ) {
            const auto pattern = searchLineEdit_->currentText();
            const auto detail = pattern.isEmpty() ? tr( "<empty expression>" ) : pattern.left( 96 );
            StartupProgress::message( tr( "Applying filter expression" ),
                                      tr( "%1 (%2%)" ).arg( detail ).arg( progress ) );
        }
        // Search in progress
        // We ignore 0% and 100% to avoid a flash when the search is very short
        if ( progress > 0 ) {
            // Some languages translate the plural the same as the singular, so use the full string

            searchInfoLine_->setText(
                tr( "Search in progress (%1 %)..." ).arg( QString::number( progress ) )
                + ( nbMatches.get() > 1 ? tr( " %1 matches found so far." )
                                              .arg( QString::number( nbMatches.get() ) )
                                        : tr( " %1 match found so far." )
                                              .arg( QString::number( nbMatches.get() ) ) ) );

            searchInfoLine_->displayGauge( progress );
        }
    }

    // If more (or less, e.g. come back to 0) matches have been found
    if ( nbMatches != nbMatches_ ) {
        nbMatches_ = nbMatches;

        // Recompute the content of the filtered window.
        filteredView_->updateData();

        // Update the match overview
        overview_.updateData( logData_->getNbLine() );

        // New data found icon
        if ( initialPosition > 0_lnum ) {
            changeDataStatus( DataStatus::NEW_FILTERED_DATA );
        }

        // Also update the top window for the coloured bullets.
        update();
    }

    // Try to restore the filtered window selection close to where it was
    // only for full searches to avoid disconnecting follow mode!
    if ( ( progress == 100 ) && ( initialPosition == searchStartLine_ )
         && ( !isFollowEnabled() ) ) {
        const auto currenLineIndex = logFilteredData_->getLineIndexNumber( currentLineNumber_ );
        LOG_DEBUG << "updateFilteredView: restoring selection: "
                  << " absolute line number (0based) " << currentLineNumber_ << " index "
                  << currenLineIndex;
        filteredView_->selectAndDisplayLine( currenLineIndex );
        filteredView_->setSearchLimits( searchStartLine_, searchEndLine_ );
    }

    if ( progress == 100 ) {
        startupFilterSearchInProgress_ = false;
        if ( StartupProgress::isActive() ) {
            const auto pattern = searchLineEdit_->currentText();
            const auto detail = pattern.isEmpty() ? tr( "<empty expression>" ) : pattern.left( 96 );
            StartupProgress::advance( tr( "Filter ready" ), detail );
        }
    }
}

void CrawlerWidget::jumpToMatchingLine( LineNumber filteredLineNb, LinesCount nLines,
                                        LineColumn startCol, LineLength nSymbols )
{
    const auto mainViewLine = logFilteredData_->getMatchingLineNumber( filteredLineNb );
    logMainView_->selectPortionAndDisplayLine( mainViewLine, nLines, startCol,
                                               nSymbols ); // FIXME: should be done with a signal.
}

void CrawlerWidget::updateLineNumberHandler( LineNumber line, LinesCount nLines,
                                             LineColumn startCol, LineLength nSymbols )
{
    currentLineNumber_ = line;
    currentColumnNumber_ = startCol;
    Q_EMIT newSelection( line, nLines, startCol, nSymbols );
}

void CrawlerWidget::markLinesFromMain( const klogg::vector<LineNumber>& lines )
{
    klogg::vector<LineNumber> alreadyMarkedLines;
    alreadyMarkedLines.reserve( lines.size() );

    bool markAdded = false;
    for ( const auto& line : lines ) {
        if ( line >= logData_->getNbLine() ) {
            continue;
        }

        if ( !logFilteredData_->lineTypeByLine( line ).testFlag(
                 AbstractLogData::LineTypeFlags::Mark ) ) {
            logFilteredData_->addMark( line );
            markAdded = true;
        }
        else {
            alreadyMarkedLines.push_back( line );
        }
    }

    if ( !markAdded ) {
        for ( const auto& line : alreadyMarkedLines ) {
            logFilteredData_->toggleMark( line );
        }
    }

    // Recompute the content of both window.
    filteredView_->updateData();
    logMainView_->updateData();

    // Update the match overview
    overview_.updateData( logData_->getNbLine() );

    // Also update the top window for the coloured bullets.
    update();
}

void CrawlerWidget::markLinesFromFiltered( const klogg::vector<LineNumber>& lines )
{
    klogg::vector<LineNumber> linesInMain( lines.size() );
    std::transform( lines.cbegin(), lines.cend(), linesInMain.begin(),
                    [ this ]( const auto& filteredLine ) {
                        if ( filteredLine < logData_->getNbLine() ) {
                            return logFilteredData_->getMatchingLineNumber( filteredLine );
                        }
                        else {
                            return maxValue<LineNumber>();
                        }
                    } );

    markLinesFromMain( linesInMain );
}

void CrawlerWidget::applyConfiguration()
{
    const auto& config = Configuration::get();
    QFont font = config.mainFont();

    LOG_DEBUG << "CrawlerWidget::applyConfiguration";

    registerShortcuts();

    // Whatever font we use, we should NOT use kerning
    font.setKerning( false );
    font.setFixedPitch( true );

    // Necessary on systems doing subpixel positionning (e.g. Ubuntu 12.04)
    if ( config.forceFontAntialiasing() ) {
        font.setStyleStrategy( QFont::PreferAntialias );
    }

    font.setBold( config.useBoldFont() );

    if ( config.hideAnsiColorSequences() ) {
        logData_->setPrefilter( AnsiColorSequenceRegex );
    }
    else {
        logData_->setPrefilter( {} );
    }

    logMainView_->setLineNumbersVisible( config.mainLineNumbersVisible() );

    const auto isFollowModeAllowed = config.anyFileWatchEnabled();
    logMainView_->allowFollowMode( isFollowModeAllowed );
    overview_.setVisible( config.isOverviewVisible() );
    logMainView_->refreshOverview();
    logMainView_->updateFont( font );

    for ( auto i = 0; i < tabbedFilteredView_->count(); ++i ) {
        auto fv = qobject_cast<FilteredView*>( tabbedFilteredView_->widget( i ) );
        fv->setLineNumbersVisible( config.filteredLineNumbersVisible() );
        fv->allowFollowMode( isFollowModeAllowed );
        fv->updateFont( font );
    }

    // Update the SearchLine (history)
    updateSearchCombo();

    FileWatcher::getFileWatcher().updateConfiguration();

    if ( isFollowEnabled() ) {
        changeDataStatus( DataStatus::OLD_DATA );
    }

    reloadPredefinedFilters();
}

void CrawlerWidget::enteringQuickFind()
{
    LOG_DEBUG << "CrawlerWidget::enteringQuickFind";

    // Remember who had the focus (only if it is one of our views)
    QWidget* focus_widget = QApplication::focusWidget();

    if ( ( focus_widget == logMainView_ ) || ( focus_widget == filteredView_ ) )
        qfSavedFocus_ = focus_widget;
    else
        qfSavedFocus_ = nullptr;
}

void CrawlerWidget::exitingQuickFind()
{
    // Restore the focus once the QFBar has been hidden
    if ( qfSavedFocus_ )
        qfSavedFocus_->setFocus();
}

void CrawlerWidget::loadingFinishedHandler( LoadingStatus status )
{
    LOG_INFO << "file loading finished, status " << static_cast<int>( status );

    // We need to refresh the main window because the view lines on the
    // overview have probably changed.
    overview_.updateData( logData_->getNbLine() );

    // FIXME, handle topLine
    // logMainView_->updateData( logData_, topLine );
    logMainView_->updateData();

    // Shall we Forbid starting a search when loading in progress?
    // searchButton_->setEnabled( false );

    // searchButton_->setEnabled( true );

    if ( status == LoadingStatus::Successful && restoreSearchPending_ ) {
        restorePendingSearchExpression( lazyRestoreSearchPending_ );
    }
    // See if we need to auto-refresh the search
    else if ( searchState_.isAutorefreshAllowed() ) {
        searchEndLine_ = LineNumber( logData_->getNbLine().get() );
        if ( searchState_.isFileTruncated() )
            // We need to restart the search
            replaceCurrentSearch( searchLineEdit_->currentText(), true );
        else
            logFilteredData_->updateSearch( searchStartLine_, searchEndLine_ );
    }
    else if ( status != LoadingStatus::Successful ) {
        // Avoid blocking startup waiters forever on failed loads.
        restoreSearchPending_ = false;
        startupFilterSearchInProgress_ = false;
    }

    // Set the encoding for the views
    updateEncoding();

    clearSearchLimits();

    // Also change the data available icon
    if ( firstLoadDone_ ) {
        changeDataStatus( DataStatus::NEW_DATA );
    }
    else {
        firstLoadDone_ = true;
        for ( const auto& m : savedMarkedLines_ ) {
            logFilteredData_->addMark( m );
        }
        // Only the shown tab takes the keys: a file that finishes loading in a background tab
        // must not move focus away from what the user is typing into (an armed terminal included).
        if ( !isHidden() ) {
            logMainView_->setFocus();
        }
    }

    loadingInProgress_ = false;
    Q_EMIT loadingFinished( status );
}

void CrawlerWidget::fileChangedHandler( MonitoredFileStatus status )
{
    // Handle the case where the file has been truncated
    if ( status == MonitoredFileStatus::Truncated ) {
        // Clear all marks (TODO offer the option to keep them)
        logFilteredData_->clearMarks();
        if ( !searchInfoLine_->text().isEmpty() ) {
            // Invalidate the search
            constexpr auto DropCache = true;
            logFilteredData_->clearSearch( DropCache );
            filteredView_->updateData();
            searchState_.truncateFile();
            printSearchInfoMessage();
            nbMatches_ = 0_lcount;
        }
    }
}

AbstractLogView* CrawlerWidget::pluginLogView() const
{
    if ( filteredView_ != nullptr
         && ( filteredView_->hasFocus() || filteredView_ == qfSavedFocus_ ) ) {
        return filteredView_;
    }
    return logMainView_;
}

AbstractLogView* CrawlerWidget::mainLogView() const
{
    return logMainView_;
}

// Returns a pointer to the window in which the search should be done
AbstractLogView* CrawlerWidget::activeView() const
{
    QWidget* activeView;

    // Search in the window that has focus, or the window where 'Find' was
    // called from, or the main window.
    if ( filteredView_->hasFocus() || logMainView_->hasFocus() )
        activeView = QApplication::focusWidget();
    else
        activeView = qfSavedFocus_;

    if ( activeView ) {
        auto* view = qobject_cast<AbstractLogView*>( activeView );
        return view;
    }
    else {
        LOG_WARNING << "No active view, defaulting to logMainView";
        return logMainView_;
    }
}

void CrawlerWidget::searchForward()
{
    LOG_DEBUG << "CrawlerWidget::searchForward";

    activeView()->searchForward();
}

void CrawlerWidget::searchBackward()
{
    LOG_DEBUG << "CrawlerWidget::searchBackward";

    activeView()->searchBackward();
}

void CrawlerWidget::resetStateOnSearchPatternChanges()
{
    // We suspend auto-refresh

    searchState_.changeExpression();
    printSearchInfoMessage( logFilteredData_->getNbMatches() );
}

void CrawlerWidget::searchRefreshChangedHandler( bool isRefreshing )
{
    searchState_.setAutorefresh( isRefreshing );

    if ( isRefreshing && !searchLineEdit_->currentText().isEmpty() ) {
        // Enabling auto-refresh compiles and starts a fresh search.
        // Toggling auto-refresh off/on should force recompilation.
        replaceCurrentSearch( searchLineEdit_->currentText(), true, true );
        return;
    }

    printSearchInfoMessage( logFilteredData_->getNbMatches() );
}

void CrawlerWidget::matchCaseChangedHandler( bool shouldMatchCase )
{
    searchLineCompleter_->setCaseSensitivity( shouldMatchCase ? Qt::CaseSensitive
                                                              : Qt::CaseInsensitive );

    resetStateOnSearchPatternChanges();
}

void CrawlerWidget::booleanCombiningChangedHandler( bool )
{
    updateMatchModeCompatibility();
    resetStateOnSearchPatternChanges();
}

void CrawlerWidget::useRegexpChangeHandler( bool )
{
    resetStateOnSearchPatternChanges();
}

void CrawlerWidget::searchTextChangeHandler( QString )
{
    resetStateOnSearchPatternChanges();
    updatePredefinedFiltersWidget();
}

void CrawlerWidget::changeFilteredViewVisibility( int index )
{
    QStandardItem* item = visibilityModel_->item( index );
    auto visibility = item->data().value<FilteredView::Visibility>();

    filteredView_->setVisibility( visibility );

    if ( logFilteredData_->getNbLine() > 0_lcount ) {
        const auto lineIndex = logFilteredData_->getLineIndexNumber( currentLineNumber_ );
        filteredView_->selectAndDisplayLine( lineIndex );
    }
}

void CrawlerWidget::setSearchPatternFromPredefinedFilters( const QList<PredefinedFilter>& filters )
{
    QString searchPattern;
    for ( const auto& filter : filters ) {
        combinePatterns( searchPattern, escapeSearchPattern( filter.pattern, filter.useRegex ) );
    }
    pendingFilterSelection_ = PredefinedFilterSelection{ filters, searchPattern };
    setSearchPattern( searchPattern );
}

std::shared_ptr<const MatchLabeler>
CrawlerWidget::makeMatchLabeler( const FilteredView* view, const QString& searchText,
                                 const RegularExpressionPattern& pattern )
{
    // Name the predefined filters only while the search text is still their combination.
    const bool fromFilters = !pendingFilterSelection_.filters.isEmpty()
                             && searchText == pendingFilterSelection_.searchText;
    if ( fromFilters ) {
        viewFilterSelections_[ view ] = pendingFilterSelection_;
    }
    else {
        viewFilterSelections_.erase( view );
    }
    const auto& filters
        = fromFilters ? pendingFilterSelection_.filters : QList<PredefinedFilter>{};
    // Without the selection (a search restored from the session, picked from the history or run
    // in all tabs), the quoted terms of a boolean search are matched to the filters by pattern.
    const auto knownFilters = predefinedFilters_->filters();
    auto labeler = std::make_shared<const MatchLabeler>(
        MatchLabeler::fromSearch( pattern, filters, knownFilters ) );
    LOG_DEBUG << "Matched-by labels for search: predefined filters=" << filters.size()
              << ", known filters=" << knownFilters.size() << ", empty=" << labeler->isEmpty();
    return labeler;
}

void CrawlerWidget::clearFilteredResults()
{
    clearResultsOf( filteredView_ );
}

void CrawlerWidget::clearResultsOf( FilteredView* view )
{
    const auto entry = filteredViewsData_.find( view );
    if ( entry == filteredViewsData_.end() || !entry->second->hasCurrentRegexp() ) {
        LOG_DEBUG << "Clear filtered results ignored: no active search in this view";
        return;
    }
    const auto filteredData = entry->second;

    // Progress of this search already queued describes the matches being forgotten: drop it
    // until this marker, queued behind it, has been delivered.
    const QObject* const progressSource = filteredData.get();
    ++pendingClearMarkers_[ progressSource ];
    QMetaObject::invokeMethod(
        this,
        [ this, progressSource ] {
            const auto marker = pendingClearMarkers_.find( progressSource );
            if ( marker != pendingClearMarkers_.end() && --marker->second <= 0 ) {
                pendingClearMarkers_.erase( marker );
            }
        },
        Qt::QueuedConnection );

    filteredData->forgetResults();
    view->updateData();
    const bool stillSearching = filteredData->isSearchRunning();
    LOG_INFO << "Filtered results cleared; lines from " << filteredData->resultsStartLine()
             << " are still searched, scan running=" << stillSearching
             << ", active tab=" << ( view == filteredView_ );
    if ( view != filteredView_ ) {
        // A kept tab that is not shown: its search state is not on the search line.
        return;
    }

    nbMatches_ = filteredData->getNbMatches();
    overview_.updateData( logData_->getNbLine() );
    overviewWidget_->update();
    if ( !stillSearching ) {
        startupFilterSearchInProgress_ = false;
        stopButton_->setEnabled( false );
        stopButton_->hide();
        searchButton_->show();
        clearButton_->show();
        searchInfoLine_->hideGauge();
    }
    // Otherwise the scan goes on from where it was and reports its own progress.
    printSearchInfoMessage( nbMatches_ );
}

QString CrawlerWidget::escapeSearchPattern( const QString& pattern, bool isRegex ) const
{
    auto escapedPattern = ( !isRegex && useRegexpButton_->isChecked() )
                              ? QRegularExpression::escape( pattern )
                              : pattern;

    if ( booleanButton_->isChecked() ) {
        escapedPattern.replace( '"', "\"" ).prepend( '"' ).append( '"' );
    }

    return escapedPattern;
}

QString& CrawlerWidget::combinePatterns( QString& currentPattern, const QString& newPattern ) const
{
    if ( !currentPattern.isEmpty() ) {
        if ( booleanButton_->isChecked() ) {
            currentPattern.append( " or " );
        }
        else if ( useRegexpButton_->isChecked() ) {
            currentPattern.append( '|' );
        }
    }

    currentPattern.append( newPattern );

    return currentPattern;
}

void CrawlerWidget::addToSearch( const QString& searchString )
{
    const auto newPattern = escapeSearchPattern( searchString );
    QString currentPattern = searchLineEdit_->currentText();
    setSearchPattern( combinePatterns( currentPattern, newPattern ) );
}

void CrawlerWidget::excludeFromSearch( const QString& searchString )
{
    QString currentPattern = searchLineEdit_->currentText();

    const auto wasInBooleanCombinationMode = booleanButton_->isChecked();
    if ( !wasInBooleanCombinationMode ) {
        currentPattern.replace( '"', "\"" ).prepend( '"' ).append( '"' );
    }

    booleanButton_->setChecked( true );

    const auto newPattern = escapeSearchPattern( searchString );

    if ( !currentPattern.isEmpty() ) {
        currentPattern.append( " and " );
    }

    currentPattern.append( "not(" ).append( newPattern ).append( ')' );
    setSearchPattern( currentPattern );
}

void CrawlerWidget::replaceSearch( const QString& searchString )
{
    setSearchPattern( escapeSearchPattern( searchString ) );
}

void CrawlerWidget::setSearchPattern( const QString& searchPattern )
{
    setSearchPattern( searchPattern, true );
}

void CrawlerWidget::setSearchPattern( const QString& searchPattern, bool allowAutoRun )
{
    searchLineEdit_->setEditText( searchPattern );
    updatePredefinedFiltersWidget();
    // Set the focus to lineEdit so that the user can press 'Return' immediately
    searchLineEdit_->lineEdit()->setFocus();

    if ( allowAutoRun && Configuration::get().autoRunSearchOnPatternChange() ) {
        dispatchToObject( [ this ] { startSearchFromSearchLine(); }, this );
    }
}

SearchOptions CrawlerWidget::currentSearchOptions() const
{
    SearchOptions options;
    options.contextBefore = static_cast<uint64_t>( beforeContextSpinBox_->value() );
    options.contextAfter = static_cast<uint64_t>( afterContextSpinBox_->value() );
    if ( maxMatchesCheckBox_->isChecked() ) {
        options.maxMatches = static_cast<uint64_t>( maxMatchesSpinBox_->value() );
    }
    return options;
}

MatchMode CrawlerWidget::currentMatchMode() const
{
    return static_cast<MatchMode>( matchModeComboBox_->currentData().toInt() );
}

void CrawlerWidget::updateMatchModeCompatibility()
{
    const bool booleanSearch = booleanButton_->isChecked();
    const auto wholeLineIndex
        = matchModeComboBox_->findData( static_cast<int>( MatchMode::WholeLine ) );
    if ( auto* model = qobject_cast<QStandardItemModel*>( matchModeComboBox_->model() );
         model != nullptr && wholeLineIndex >= 0 ) {
        model->item( wholeLineIndex )->setEnabled( !booleanSearch );
    }

    if ( booleanSearch && currentMatchMode() == MatchMode::WholeLine ) {
        matchModeComboBox_->setCurrentIndex(
            matchModeComboBox_->findData( static_cast<int>( MatchMode::Contains ) ) );
    }
    booleanButton_->setEnabled( currentMatchMode() != MatchMode::WholeLine );
}

void CrawlerWidget::mouseHoveredOverMatch( LineNumber line )
{
    const auto line_in_mainview = logFilteredData_->getMatchingLineNumber( line );

    overviewWidget_->highlightLine( line_in_mainview );
}

void CrawlerWidget::activityDetected()
{
    changeDataStatus( DataStatus::OLD_DATA );
}

void CrawlerWidget::setSearchLimits( LineNumber startLine, LineNumber endLine )
{
    searchStartLine_ = startLine;
    searchEndLine_ = endLine;

    logMainView_->setSearchLimits( startLine, endLine );
    filteredView_->setSearchLimits( startLine, endLine );
}

void CrawlerWidget::clearSearchLimits()
{
    setSearchLimits( 0_lnum, LineNumber( logData_->getNbLine().get() ) );
}

//
// Private functions
//

// Build the widget and connect all the signals, this must be done once
// the data are attached.
void CrawlerWidget::setup()
{
    LOG_INFO << "Setup crawler widget";
    setOrientation( Qt::Vertical );

    assert( logData_ );
    assert( logFilteredData_ );

    // The views
    auto bottomWindow = new QWidget;
    bottomWindow->setContentsMargins( 2, 0, 2, 0 );

    overviewWidget_ = new OverviewWidget();
    overviewWidget_->setObjectName( QStringLiteral( "overviewWidget" ) );
    logMainView_
        = new LogMainView( logData_.get(), quickFindPattern_.get(), &overview_, overviewWidget_ );
    logMainView_->setObjectName( QStringLiteral( "logMainView" ) );
    logMainView_->setContentsMargins( 2, 0, 2, 0 );

    filteredView_ = new FilteredView( logFilteredData_.get(), quickFindPattern_.get() );
    filteredView_->setObjectName( QStringLiteral( "filteredView" ) );
    filteredViewsData_[ filteredView_ ] = logFilteredData_;
    filteredView_->setContentsMargins( 2, 0, 2, 0 );

    overviewWidget_->setOverview( &overview_ );
    overviewWidget_->setParent( logMainView_ );

    // Connect the search to the top view
    logMainView_->useNewFiltering( logFilteredData_.get() );

    // Construct the visibility button
    using VisibilityFlags = LogFilteredData::VisibilityFlags;
    visibilityModel_ = new QStandardItemModel( this );

    QStandardItem* marksAndMatchesItem = new QStandardItem( tr( "Marks and matches" ) );
    marksAndMatchesItem->setData(
        QVariant::fromValue( VisibilityFlags::Marks | VisibilityFlags::Matches ) );
    visibilityModel_->appendRow( marksAndMatchesItem );

    QStandardItem* marksItem = new QStandardItem( tr( "Marks" ) );
    marksItem->setData( QVariant::fromValue<FilteredView::Visibility>( VisibilityFlags::Marks ) );
    visibilityModel_->appendRow( marksItem );

    QStandardItem* matchesItem = new QStandardItem( tr( "Matches" ) );
    matchesItem->setData(
        QVariant::fromValue<FilteredView::Visibility>( VisibilityFlags::Matches ) );
    visibilityModel_->appendRow( matchesItem );

    auto* visibilityView = new QListView( this );
    visibilityView->setMovement( QListView::Static );
    // visibilityView->setMinimumWidth( 170 ); // Only needed with custom style-sheet

    auto* visibilityCombo = new WidePopupComboBox();
    visibilityBox_ = visibilityCombo;
    visibilityBox_->setObjectName( QStringLiteral( "visibilityComboBox" ) );
    visibilityBox_->setAccessibleName( tr( "Filtered view visibility" ) );
    visibilityBox_->setModel( visibilityModel_ );
    visibilityBox_->setView( visibilityView );

    // Select "Marks and matches" by default (same default as the filtered view)
    visibilityBox_->setCurrentIndex( 0 );
    visibilityBox_->setContentsMargins( 2, 2, 2, 2 );

    // TODO: Maybe there is some way to set the popup width to be
    // sized-to-content (as it is when the stylesheet is not overriden) in the
    // stylesheet as opposed to setting a hard min-width on the view above.
    /*visibilityBox_->setStyleSheet( " \
        QComboBox:on {\
            padding: 1px 2px 1px 6px;\
            width: 19px;\
        } \
        QComboBox:!on {\
            padding: 1px 2px 1px 7px;\
            width: 19px;\
            height: 16px;\
            border: 1px solid gray;\
        } \
        QComboBox::drop-down::down-arrow {\
            width: 0px;\
            border-width: 0px;\
        } \
" );*/

    // Construct the Search Info line
    searchInfoLine_ = new InfoLine();
    searchInfoLine_->setObjectName( QStringLiteral( "searchInfoLine" ) );
    searchInfoLine_->setFrameStyle( QFrame::StyledPanel );
    searchInfoLine_->setFrameShadow( QFrame::Sunken );
    searchInfoLine_->setLineWidth( 1 );
    searchInfoLine_->setSizePolicy( QSizePolicy::Minimum, QSizePolicy::Minimum );
    auto searchInfoLineSizePolicy = searchInfoLine_->sizePolicy();
    searchInfoLineSizePolicy.setRetainSizeWhenHidden( false );
    searchInfoLine_->setSizePolicy( searchInfoLineSizePolicy );
    searchInfoLineDefaultPalette_ = this->palette();
    searchInfoLine_->setContentsMargins( 2, 2, 2, 2 );

    matchCaseButton_ = new QToolButton();
    matchCaseButton_->setObjectName( QStringLiteral( "matchCaseButton" ) );
    matchCaseButton_->setAccessibleName( tr( "Match case" ) );
    matchCaseButton_->setToolTip( tr( "Match case" ) );
    matchCaseButton_->setCheckable( true );
    matchCaseButton_->setFocusPolicy( Qt::NoFocus );
    matchCaseButton_->setContentsMargins( 2, 2, 2, 2 );

    useRegexpButton_ = new QToolButton();
    useRegexpButton_->setObjectName( QStringLiteral( "useRegexpButton" ) );
    useRegexpButton_->setAccessibleName( tr( "Use regex" ) );
    useRegexpButton_->setToolTip( tr( "Use regex" ) );
    useRegexpButton_->setCheckable( true );
    useRegexpButton_->setFocusPolicy( Qt::NoFocus );
    useRegexpButton_->setContentsMargins( 2, 2, 2, 2 );

    inverseButton_ = new QToolButton();
    inverseButton_->setObjectName( QStringLiteral( "inverseMatchButton" ) );
    inverseButton_->setAccessibleName( tr( "Inverse match" ) );
    inverseButton_->setToolTip( tr( "Inverse match" ) );
    inverseButton_->setCheckable( true );
    inverseButton_->setFocusPolicy( Qt::NoFocus );
    inverseButton_->setContentsMargins( 2, 2, 2, 2 );

    booleanButton_ = new QToolButton();
    booleanButton_->setObjectName( QStringLiteral( "booleanSearchButton" ) );
    booleanButton_->setAccessibleName( tr( "Boolean search" ) );
    booleanButton_->setToolTip( tr( "Enable regular expression logical combining" ) );
    booleanButton_->setCheckable( true );
    booleanButton_->setFocusPolicy( Qt::NoFocus );
    booleanButton_->setContentsMargins( 2, 2, 2, 2 );

    searchRefreshButton_ = new QToolButton();
    searchRefreshButton_->setObjectName( QStringLiteral( "searchRefreshButton" ) );
    searchRefreshButton_->setAccessibleName( tr( "Auto-refresh" ) );
    searchRefreshButton_->setToolTip( tr( "Auto-refresh" ) );
    searchRefreshButton_->setCheckable( true );
    searchRefreshButton_->setFocusPolicy( Qt::NoFocus );
    searchRefreshButton_->setContentsMargins( 2, 2, 2, 2 );

    advancedFilterButton_ = new QToolButton();
    advancedFilterButton_->setObjectName( QStringLiteral( "advancedFilterButton" ) );
    advancedFilterButton_->setAccessibleName( tr( "Advanced filter options" ) );
    advancedFilterButton_->setToolTip( tr( "Context, match mode, and maximum matches" ) );
    advancedFilterButton_->setText( tr( "Advanced" ) );
    advancedFilterButton_->setPopupMode( QToolButton::InstantPopup );
    advancedFilterButton_->setFocusPolicy( Qt::NoFocus );

    auto* advancedFilterMenu = new QMenu( advancedFilterButton_ );
    advancedFilterMenu->setObjectName( QStringLiteral( "advancedFilterMenu" ) );
    advancedFilterMenu->setAccessibleName( tr( "Advanced filter options" ) );
    auto* advancedFilterPanel = new QWidget( advancedFilterMenu );
    advancedFilterPanel->setObjectName( QStringLiteral( "advancedFilterPanel" ) );
    advancedFilterPanel->setAccessibleName( tr( "Advanced filter options" ) );
    auto* advancedFilterLayout = new QFormLayout( advancedFilterPanel );

    beforeContextSpinBox_ = new QSpinBox( advancedFilterPanel );
    beforeContextSpinBox_->setObjectName( QStringLiteral( "beforeContextSpinBox" ) );
    beforeContextSpinBox_->setAccessibleName( tr( "Before context lines" ) );
    beforeContextSpinBox_->setRange( 0, std::numeric_limits<int>::max() );
    beforeContextSpinBox_->setToolTip( tr( "Source lines shown before each true match" ) );
    advancedFilterLayout->addRow( tr( "Before:" ), beforeContextSpinBox_ );

    afterContextSpinBox_ = new QSpinBox( advancedFilterPanel );
    afterContextSpinBox_->setObjectName( QStringLiteral( "afterContextSpinBox" ) );
    afterContextSpinBox_->setAccessibleName( tr( "After context lines" ) );
    afterContextSpinBox_->setRange( 0, std::numeric_limits<int>::max() );
    afterContextSpinBox_->setToolTip( tr( "Source lines shown after each true match" ) );
    advancedFilterLayout->addRow( tr( "After:" ), afterContextSpinBox_ );

    linkContextCheckBox_ = new QCheckBox( tr( "Link Before and After" ), advancedFilterPanel );
    linkContextCheckBox_->setObjectName( QStringLiteral( "linkContextCheckBox" ) );
    linkContextCheckBox_->setAccessibleName( tr( "Link Before and After context counts" ) );
    linkContextCheckBox_->setChecked( true );
    advancedFilterLayout->addRow( QString{}, linkContextCheckBox_ );

    matchModeComboBox_ = new QComboBox( advancedFilterPanel );
    matchModeComboBox_->setObjectName( QStringLiteral( "matchModeComboBox" ) );
    matchModeComboBox_->setAccessibleName( tr( "Filter match mode" ) );
    matchModeComboBox_->addItem( tr( "Contains" ), static_cast<int>( MatchMode::Contains ) );
    matchModeComboBox_->addItem( tr( "Whole word" ), static_cast<int>( MatchMode::WholeWord ) );
    matchModeComboBox_->addItem( tr( "Whole line" ), static_cast<int>( MatchMode::WholeLine ) );
    advancedFilterLayout->addRow( tr( "Match mode:" ), matchModeComboBox_ );

    auto* maximumRow = new QWidget( advancedFilterPanel );
    auto* maximumLayout = new QHBoxLayout( maximumRow );
    maximumLayout->setContentsMargins( 0, 0, 0, 0 );
    maxMatchesCheckBox_ = new QCheckBox( tr( "Limit" ), maximumRow );
    maxMatchesCheckBox_->setObjectName( QStringLiteral( "maxMatchesCheckBox" ) );
    maxMatchesCheckBox_->setAccessibleName( tr( "Enable maximum match count" ) );
    maxMatchesSpinBox_ = new QSpinBox( maximumRow );
    maxMatchesSpinBox_->setObjectName( QStringLiteral( "maxMatchesSpinBox" ) );
    maxMatchesSpinBox_->setAccessibleName( tr( "Maximum match count" ) );
    maxMatchesSpinBox_->setRange( 0, std::numeric_limits<int>::max() );
    maxMatchesSpinBox_->setValue( 1000 );
    maxMatchesSpinBox_->setEnabled( false );
    maximumLayout->addWidget( maxMatchesCheckBox_ );
    maximumLayout->addWidget( maxMatchesSpinBox_ );
    advancedFilterLayout->addRow( tr( "Maximum matches:" ), maximumRow );

    auto* advancedFilterAction = new QWidgetAction( advancedFilterMenu );
    advancedFilterAction->setDefaultWidget( advancedFilterPanel );
    advancedFilterMenu->addAction( advancedFilterAction );
    advancedFilterButton_->setMenu( advancedFilterMenu );

    // Construct the Search line
    searchLineCompleter_ = new QCompleter( savedSearches_->recentSearches(), this );
    auto* searchCombo = new WidePopupComboBox;
    searchLineEdit_ = searchCombo;
    searchLineEdit_->setObjectName( QStringLiteral( "searchLineEdit" ) );
    searchLineEdit_->setAccessibleName( tr( "Search pattern history" ) );
    searchLineEdit_->setEditable( true );
    searchLineEdit_->setCompleter( searchLineCompleter_ );
    searchLineEdit_->addItems( savedSearches_->recentSearches() );
    searchLineEdit_->setCurrentIndex( -1 );
    searchLineEdit_->clearEditText();
    searchLineEdit_->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Minimum );
    searchLineEdit_->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
    searchLineEdit_->lineEdit()->setObjectName( QStringLiteral( "searchLineEditInner" ) );
    searchLineEdit_->lineEdit()->setAccessibleName( tr( "Search pattern" ) );
    searchLineEdit_->lineEdit()->setMaxLength( std::numeric_limits<int>::max() / 1024 );
    searchLineEdit_->setContentsMargins( 2, 2, 2, 2 );

    QAction* clearSearchHistoryAction = new QAction( tr( "Clear search history" ), this );
    QAction* editSearchHistoryAction = new QAction( tr( "Edit search history" ), this );
    QAction* saveAsPredefinedFilterAction = new QAction( tr( "Save as Filter" ), this );

    searchLineContextMenu_ = searchLineEdit_->lineEdit()->createStandardContextMenu();
    searchLineContextMenu_->addSeparator();
    searchLineContextMenu_->addAction( saveAsPredefinedFilterAction );
    searchLineContextMenu_->addSeparator();
    searchLineContextMenu_->addAction( editSearchHistoryAction );
    searchLineContextMenu_->addAction( clearSearchHistoryAction );
    searchLineEdit_->setContextMenuPolicy( Qt::CustomContextMenu );

    setFocusProxy( searchLineEdit_ );

    clearButton_ = new QToolButton();
    clearButton_->setObjectName( QStringLiteral( "clearSearchButton" ) );
    clearButton_->setAccessibleName( tr( "Clear search text" ) );
    clearButton_->setText( tr( "Clear search text" ) );
    clearButton_->setAutoRaise( true );
    clearButton_->setContentsMargins( 2, 2, 2, 2 );

    searchButton_ = new QToolButton();
    searchButton_->setObjectName( QStringLiteral( "searchButton" ) );
    searchButton_->setAccessibleName( tr( "Search" ) );
    searchButton_->setText( tr( "Search" ) );
    searchButton_->setAutoRaise( true );
    searchButton_->setContentsMargins( 2, 2, 2, 2 );

    keepSearchResultsButton_ = new QToolButton();
    keepSearchResultsButton_->setObjectName( QStringLiteral( "keepSearchResultsButton" ) );
    keepSearchResultsButton_->setAccessibleName( tr( "Keep results" ) );
    keepSearchResultsButton_->setText( tr( "Keep Results" ) );
    keepSearchResultsButton_->setToolTip(
        tr( "Keep these results and show subsequent results in a new window" ) );
    keepSearchResultsButton_->setCheckable( true );
    keepSearchResultsButton_->setContentsMargins( 2, 2, 2, 2 );

    searchAllTabsButton_ = new QToolButton();
    searchAllTabsButton_->setObjectName( QStringLiteral( "searchAllTabsButton" ) );
    searchAllTabsButton_->setAccessibleName( tr( "In all open tabs" ) );
    searchAllTabsButton_->setText( tr( "All Tabs" ) );
    searchAllTabsButton_->setToolTip(
        tr( "In all open tabs: every open tab's filtered view runs this search" ) );
    searchAllTabsButton_->setCheckable( true );
    searchAllTabsButton_->setContentsMargins( 2, 2, 2, 2 );

    clearResultsButton_ = new QToolButton();
    clearResultsButton_->setObjectName( QStringLiteral( "clearFilteredResultsButton" ) );
    clearResultsButton_->setAccessibleName( tr( "Clear results" ) );
    clearResultsButton_->setText( tr( "Clear Results" ) );
    clearResultsButton_->setToolTip(
        tr( "Clear the filtered view; new matching lines keep arriving. Search again to "
            "restore all results." ) );
    clearResultsButton_->setAutoRaise( true );
    clearResultsButton_->setFocusPolicy( Qt::NoFocus );
    clearResultsButton_->setContentsMargins( 2, 2, 2, 2 );

    stopButton_ = new QToolButton();
    stopButton_->setObjectName( QStringLiteral( "stopSearchButton" ) );
    stopButton_->setAccessibleName( tr( "Stop search" ) );
    stopButton_->setAutoRaise( true );
    stopButton_->setEnabled( false );
    stopButton_->setVisible( false );
    stopButton_->setContentsMargins( 2, 2, 2, 2 );

    predefinedFilters_ = new PredefinedFiltersComboBox( this );
    predefinedFilters_->setObjectName( QStringLiteral( "predefinedFiltersComboBox" ) );
    predefinedFilters_->setAccessibleName( tr( "Predefined filters" ) );

    // The search bar is a widget of its own, so a narrow pane can fold its least important
    // buttons into an overflow menu and keep the search pattern box usable.
    auto* searchBar = new QWidget;
    searchBar->setObjectName( QStringLiteral( "searchBar" ) );
    auto* searchLineLayout = new QHBoxLayout( searchBar );
    searchLineLayout->setContentsMargins( 2, 2, 2, 2 );

    searchLineLayout->addWidget( visibilityBox_ );
    searchLineLayout->addWidget( matchCaseButton_ );
    searchLineLayout->addWidget( useRegexpButton_ );
    searchLineLayout->addWidget( inverseButton_ );
    searchLineLayout->addWidget( booleanButton_ );
    searchLineLayout->addWidget( searchRefreshButton_ );
    searchLineLayout->addWidget( advancedFilterButton_ );
    searchLineLayout->addWidget( predefinedFilters_ );
    searchLineLayout->addWidget( searchLineEdit_ );
    searchLineLayout->addWidget( clearButton_ );
    searchLineLayout->addWidget( searchButton_ );
    searchLineLayout->addWidget( keepSearchResultsButton_ );
    searchLineLayout->addWidget( searchAllTabsButton_ );
    searchLineLayout->addWidget( stopButton_ );
    searchLineLayout->addWidget( clearResultsButton_ );
    searchLineLayout->addWidget( searchInfoLine_ );

    // The pattern box keeps room for a typical pattern; the info line ("301 matches found")
    // and the two other combo boxes give way first.
    searchLineEdit_->setMinimumWidth( searchLineEdit_->fontMetrics().averageCharWidth()
                                      * SearchPatternMinimumChars );
    searchCombo->setPopupWidthReference( searchBar );
    // Shrunk to a few characters, the visibility list still opens readable.
    visibilityCombo->setPopupWidthReference( visibilityCombo );
    for ( auto* comboBox : { visibilityBox_, static_cast<QComboBox*>( predefinedFilters_ ) } ) {
        comboBox->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
        comboBox->setMinimumContentsLength( ShrunkComboBoxChars );
        comboBox->setSizePolicy( QSizePolicy::Preferred, QSizePolicy::Fixed );
    }
    searchInfoLine_->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Minimum );
    searchInfoLine_->setMinimumWidth( 0 );

    auto* overflowButton = new QToolButton;
    overflowButton->setObjectName( QStringLiteral( "searchBarOverflowButton" ) );
    overflowButton->setAccessibleName( tr( "More search options" ) );
    overflowButton->setToolTip( tr( "More search options" ) );
    overflowButton->setText( QStringLiteral( "»" ) );
    overflowButton->setAutoRaise( true );
    overflowButton->setFocusPolicy( Qt::NoFocus );
    searchLineLayout->addWidget( overflowButton );

    auto* collapser = new SearchBarCollapser( searchBar, overflowButton );
    // In collapse order: the first folds first.
    const auto mirror = [ collapser ]( QToolButton* button ) {
        collapser->addCollapsible( button, SearchBarCollapser::mirrorAction( button, collapser ) );
    };
    mirror( keepSearchResultsButton_ );
    mirror( clearResultsButton_ );
    {
        auto* advanced = new QAction( tr( "Advanced filter options..." ), collapser );
        connect( advanced, &QAction::triggered, this, [ this, overflowButton ] {
            if ( auto* menu = advancedFilterButton_->menu() ) {
                menu->popup( overflowButton->mapToGlobal( QPoint{ 0, overflowButton->height() } ) );
            }
        } );
        collapser->addCollapsible( advancedFilterButton_, advanced );
    }
    mirror( searchRefreshButton_ );
    mirror( booleanButton_ );
    mirror( inverseButton_ );
    mirror( useRegexpButton_ );
    mirror( matchCaseButton_ );
    {
        // Last of all, the visibility combo folds into a submenu of the same choices.
        auto* visibilityMenu = new QMenu( tr( "Show" ), overflowButton );
        visibilityMenu->setObjectName( QStringLiteral( "searchBarVisibilityMenu" ) );
        connect( visibilityMenu, &QMenu::aboutToShow, this, [ this, visibilityMenu ] {
            visibilityMenu->clear();
            auto* group = new QActionGroup( visibilityMenu );
            for ( int index = 0; index < visibilityBox_->count(); ++index ) {
                auto* choice = visibilityMenu->addAction( visibilityBox_->itemText( index ) );
                choice->setCheckable( true );
                choice->setChecked( index == visibilityBox_->currentIndex() );
                choice->setActionGroup( group );
                connect( choice, &QAction::triggered, this,
                         [ this, index ] { visibilityBox_->setCurrentIndex( index ); } );
            }
        } );
        collapser->addCollapsible( visibilityBox_, visibilityMenu->menuAction() );
    }
    collapser->setMinimumWidthReduction( PaneWidthReduction );

    // Construct the bottom window
    tabbedFilteredView_ = new QTabWidget;
    tabbedFilteredView_->setObjectName( QStringLiteral( "filteredViewsTabWidget" ) );
    tabbedFilteredView_->setTabsClosable( true );
    if ( auto* tabBar = tabbedFilteredView_->tabBar(); tabBar != nullptr ) {
        tabBar->setObjectName( QStringLiteral( "filteredViewsTabBar" ) );
    }
    tabbedFilteredView_->addTab( filteredView_, "" );
    tabbedFilteredView_->setDocumentMode( true );
    tabbedFilteredView_->setTabBarAutoHide( true );

    auto* bottomMainLayout = new QVBoxLayout;
    bottomMainLayout->addWidget( searchBar );
    bottomMainLayout->addWidget( tabbedFilteredView_ );
    bottomMainLayout->setContentsMargins( 2, 2, 2, 2 );
    bottomWindow->setLayout( bottomMainLayout );

    addWidget( logMainView_ );
    addWidget( bottomWindow );

    // Default search checkboxes
    auto& config = Configuration::get();
    searchRefreshButton_->setChecked( config.isSearchAutoRefreshDefault() );
    matchCaseButton_->setChecked( !config.isSearchIgnoreCaseDefault() );
    useRegexpButton_->setChecked( config.mainRegexpType() == SearchRegexpType::ExtendedRegexp );
    booleanButton_->setChecked( config.isSearchLogicalCombiningDefault() );

    // Manually call the handler as it is not called when changing the state programmatically
    searchRefreshChangedHandler( searchRefreshButton_->isChecked() );
    useRegexpChangeHandler( useRegexpButton_->isChecked() );
    matchCaseChangedHandler( matchCaseButton_->isChecked() );
    booleanCombiningChangedHandler( booleanButton_->isChecked() );

    connect( beforeContextSpinBox_, QOverload<int>::of( &QSpinBox::valueChanged ), this,
             [ this ]( int value ) {
                 if ( linkContextCheckBox_->isChecked() ) {
                     const QSignalBlocker blocker( afterContextSpinBox_ );
                     afterContextSpinBox_->setValue( value );
                 }
                 resetStateOnSearchPatternChanges();
             } );
    connect( afterContextSpinBox_, QOverload<int>::of( &QSpinBox::valueChanged ), this,
             [ this ]( int value ) {
                 if ( linkContextCheckBox_->isChecked() ) {
                     const QSignalBlocker blocker( beforeContextSpinBox_ );
                     beforeContextSpinBox_->setValue( value );
                 }
                 resetStateOnSearchPatternChanges();
             } );
    connect( matchModeComboBox_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             [ this ] {
                 updateMatchModeCompatibility();
                 resetStateOnSearchPatternChanges();
             } );
    connect( maxMatchesCheckBox_, &QCheckBox::toggled, this, [ this ]( bool enabled ) {
        maxMatchesSpinBox_->setEnabled( enabled );
        resetStateOnSearchPatternChanges();
    } );
    connect( maxMatchesSpinBox_, QOverload<int>::of( &QSpinBox::valueChanged ), this,
             [ this ] { resetStateOnSearchPatternChanges(); } );

    // Default splitter position (usually overridden by the config file)
    setSizes( config.splitterSizes() );

    registerShortcuts();
    loadIcons();

    // Connect the signals
    connect( searchLineEdit_->lineEdit(), &QLineEdit::returnPressed, searchButton_,
             &QToolButton::click );
    connect( searchLineEdit_->lineEdit(), &QLineEdit::textEdited, this,
             &CrawlerWidget::searchTextChangeHandler );

    connect( searchLineEdit_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             [ this ]( auto ) { updatePredefinedFiltersWidget(); } );

    connect( predefinedFilters_, &PredefinedFiltersComboBox::filterChanged, this,
             &CrawlerWidget::setSearchPatternFromPredefinedFilters );
    // The enabled configuration packs' filters join the list (E16c): it follows their changes.
    connect( &PackFilters::instance(), &PackFilters::changed, this,
             &CrawlerWidget::reloadPredefinedFilters );

    connect( searchLineEdit_, &QWidget::customContextMenuRequested, this,
             &CrawlerWidget::showSearchContextMenu );
    connect( saveAsPredefinedFilterAction, &QAction::triggered, this,
             &CrawlerWidget::saveAsPredefinedFilter );
    connect( clearSearchHistoryAction, &QAction::triggered, this,
             &CrawlerWidget::clearSearchHistory );
    connect( editSearchHistoryAction, &QAction::triggered, this,
             &CrawlerWidget::editSearchHistory );
    connect( searchButton_, &QToolButton::clicked, this,
             &CrawlerWidget::startSearchFromSearchLine );
    connect( stopButton_, &QToolButton::clicked, this, &CrawlerWidget::stopSearch );
    connect( clearButton_, &QToolButton::clicked, searchLineEdit_, &QComboBox::clearEditText );
    connect( clearResultsButton_, &QToolButton::clicked, this,
             &CrawlerWidget::clearFilteredResults );

    connect( visibilityBox_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             &CrawlerWidget::changeFilteredViewVisibility );

    connect( logMainView_, &AbstractLogView::analyzeSelectionRequested, this, [ this ] {
        lastAnalysisView_ = logMainView_;
        Q_EMIT openRegexLabRequested();
    } );
    connect( logMainView_, &AbstractLogView::askAiRequested, this, [ this ] {
        lastAnalysisView_ = logMainView_;
        Q_EMIT askAiRequested();
    } );
    connect( logMainView_, &AbstractLogView::similarLinesRequested, this, [ this ] {
        lastAnalysisView_ = logMainView_;
        Q_EMIT similarLinesRequested();
    } );
    connect( logMainView_, &LogMainView::newSelection, this,
             [ this ]( auto ) { logMainView_->update(); } );

    connect( logMainView_, &LogMainView::newSelection, this,
             &CrawlerWidget::updateLineNumberHandler );

    connect( logMainView_, &LogMainView::markLines, this, &CrawlerWidget::markLinesFromMain );

    connect( logMainView_, &LogMainView::highlightersChange, this,
             &CrawlerWidget::applyConfiguration );

    connect( logMainView_, QOverload<const QString&>::of( &LogMainView::addToSearch ), this,
             &CrawlerWidget::addToSearch );

    connect( logMainView_, QOverload<const QString&>::of( &LogMainView::excludeFromSearch ), this,
             &CrawlerWidget::excludeFromSearch );

    connect( logMainView_, QOverload<const QString&>::of( &LogMainView::replaceSearch ), this,
             &CrawlerWidget::replaceSearch );

    // Follow option (up and down)
    connect( this, &CrawlerWidget::followSet, logMainView_, &LogMainView::followSet );
    connect( logMainView_, &LogMainView::followModeChanged, this,
             &CrawlerWidget::followModeChanged );

    connect( this, &CrawlerWidget::textWrapSet, logMainView_, &LogMainView::textWrapSet );

    // Detect activity in the views
    connect( logMainView_, &LogMainView::activity, this, &CrawlerWidget::activityDetected );

    connect( logMainView_, &LogMainView::changeSearchLimits, this,
             &CrawlerWidget::setSearchLimits );

    connect( logMainView_, &LogMainView::clearSearchLimits, this,
             &CrawlerWidget::clearSearchLimits );

    connect( tabbedFilteredView_, &QTabWidget::currentChanged, this,
             &CrawlerWidget::changeFilteredView );

    connect( tabbedFilteredView_, &QTabWidget::tabCloseRequested, this,
             &CrawlerWidget::closeFilteredView );

    connect( logMainView_, &LogMainView::saveDefaultSplitterSizes, this,
             &CrawlerWidget::saveSplitterSizes );

    connect( logMainView_, &LogMainView::changeFontSize, this, &CrawlerWidget::changeFontSize );

    connect( logFilteredData_.get(), &LogFilteredData::searchProgressed, this,
             &CrawlerWidget::updateFilteredView, Qt::QueuedConnection );
    connect( logFilteredData_.get(), &LogFilteredData::searchFailed, this,
             &CrawlerWidget::searchFailedHandler, Qt::QueuedConnection );

    // Sent load file update to MainWindow (for status update)
    connect( logData_.get(), &LogData::loadingProgressed, this, &CrawlerWidget::loadingProgressed );
    connect( logData_.get(), &LogData::loadingFinished, this,
             &CrawlerWidget::loadingFinishedHandler );
    connect( logData_.get(), &LogData::fileChanged, this, &CrawlerWidget::fileChangedHandler );

    // Search auto-refresh
    connect( searchRefreshButton_, &QPushButton::toggled, this,
             &CrawlerWidget::searchRefreshChangedHandler );

    connect( matchCaseButton_, &QPushButton::toggled, this,
             &CrawlerWidget::matchCaseChangedHandler );

    connect( useRegexpButton_, &QPushButton::toggled, this,
             &CrawlerWidget::useRegexpChangeHandler );

    connect( booleanButton_, &QPushButton::toggled, this,
             &CrawlerWidget::booleanCombiningChangedHandler );

    // Advise the parent the checkboxes have been changed
    // (for maintaining default config)
    connect( searchRefreshButton_, &QPushButton::toggled, this,
             &CrawlerWidget::searchRefreshChanged );
    connect( matchCaseButton_, &QPushButton::toggled, this, &CrawlerWidget::matchCaseChanged );

    // Switch between views
    connect( logMainView_, &AbstractLogView::clearColorLabels, this,
             &CrawlerWidget::clearColorLabels );

    connect( logMainView_, &AbstractLogView::addColorLabel, this,
             &CrawlerWidget::addColorLabelToSelection );

    connect( logMainView_, &AbstractLogView::sendSelectionToScratchpad, this,
             [ this ]() { Q_EMIT sendToScratchpad( logMainView_->getSelectedText() ); } );

    connect( logMainView_, &AbstractLogView::replaceScratchpadWithSelection, this,
             [ this ]() { Q_EMIT replaceDataInScratchpad( logMainView_->getSelectedText() ); } );

    connect( logMainView_, &AbstractLogView::sendSelectionToPreview, this,
             [ this ]( const QString& previewName ) {
                  Q_EMIT sendPreparedToPreview( preparedPreviewSelection( logMainView_ ), previewName );
             } );
    connect( logMainView_, &AbstractLogView::linePreviewRequested, this,
             &CrawlerWidget::handleLinePreviewRequested, Qt::UniqueConnection );

    connectAllFilteredViewSlots( filteredView_ );

    const auto defaultEncodingMib = config.defaultEncodingMib();
    if ( defaultEncodingMib >= 0 ) {
        encodingMib_ = defaultEncodingMib;
    }
    updatePredefinedFiltersWidget();
}

void CrawlerWidget::changeFilteredView( int tabIndex )
{
    logFilteredData_->interruptSearch();
    if ( tabIndex >= 0 ) {
        auto* tabFilteredView
            = qobject_cast<FilteredView*>( tabbedFilteredView_->widget( tabIndex ) );

        filteredView_ = tabFilteredView;
        logFilteredData_ = filteredViewsData_.at( tabFilteredView );

        if ( logFilteredData_->hasCurrentRegexp() ) {
            const auto& pattern = logFilteredData_->currentRegexp();
            const auto& options = logFilteredData_->currentSearchOptions();
            const QSignalBlocker searchBlocker( searchLineEdit_ );
            const QSignalBlocker caseBlocker( matchCaseButton_ );
            const QSignalBlocker regexBlocker( useRegexpButton_ );
            const QSignalBlocker inverseBlocker( inverseButton_ );
            const QSignalBlocker booleanBlocker( booleanButton_ );
            const QSignalBlocker beforeBlocker( beforeContextSpinBox_ );
            const QSignalBlocker afterBlocker( afterContextSpinBox_ );
            const QSignalBlocker linkBlocker( linkContextCheckBox_ );
            const QSignalBlocker modeBlocker( matchModeComboBox_ );
            const QSignalBlocker maxEnabledBlocker( maxMatchesCheckBox_ );
            const QSignalBlocker maxValueBlocker( maxMatchesSpinBox_ );

            searchLineEdit_->setEditText( pattern.pattern );
            matchCaseButton_->setChecked( pattern.isCaseSensitive );
            useRegexpButton_->setChecked( !pattern.isPlainText );
            inverseButton_->setChecked( pattern.isExclude );
            booleanButton_->setChecked( pattern.isBoolean );
            beforeContextSpinBox_->setValue( static_cast<int>(
                std::min<uint64_t>( options.contextBefore, std::numeric_limits<int>::max() ) ) );
            afterContextSpinBox_->setValue( static_cast<int>(
                std::min<uint64_t>( options.contextAfter, std::numeric_limits<int>::max() ) ) );
            linkContextCheckBox_->setChecked( options.contextBefore == options.contextAfter );
            matchModeComboBox_->setCurrentIndex(
                matchModeComboBox_->findData( static_cast<int>( pattern.matchMode ) ) );
            maxMatchesCheckBox_->setChecked( options.maxMatches.has_value() );
            maxMatchesSpinBox_->setEnabled( options.maxMatches.has_value() );
            if ( options.maxMatches ) {
                maxMatchesSpinBox_->setValue( static_cast<int>(
                    std::min<uint64_t>( *options.maxMatches, std::numeric_limits<int>::max() ) ) );
            }
            updateMatchModeCompatibility();
            nbMatches_ = logFilteredData_->getNbMatches();
            // The search line now holds this tab's search: so do the filters that named it.
            const auto selection = viewFilterSelections_.find( tabFilteredView );
            pendingFilterSelection_ = selection != viewFilterSelections_.end()
                                          ? selection->second
                                          : PredefinedFilterSelection{};
            LOG_INFO << "Restored retained filter tab options mode="
                     << matchModeName( pattern.matchMode ) << " before=" << options.contextBefore
                     << " after=" << options.contextAfter << " max="
                     << ( options.maxMatches ? QString::number( *options.maxMatches )
                                             : QStringLiteral( "unlimited" ) );
        }

        Q_EMIT filteredViewChanged();

        logMainView_->useNewFiltering( logFilteredData_.get() );
        changeFilteredViewVisibility( visibilityBox_->currentIndex() );
    }
}

void CrawlerWidget::closeFilteredView( int tabIndex )
{
    auto* tabFilteredView = tabbedFilteredView_->widget( tabIndex );
    connect( tabFilteredView, &QObject::destroyed, this, &CrawlerWidget::filteredViewDestroyed );
    tabFilteredView->deleteLater();
}

void CrawlerWidget::filteredViewDestroyed( QObject* view )
{
    // destroyed() comes after ~FilteredView, so qobject_cast no longer finds a FilteredView: the
    // entry is found by the QObject address of its key (a static_cast only adjusts the pointer).
    const auto entry = std::find_if(
        filteredViewsData_.begin(), filteredViewsData_.end(),
        [ view ]( const auto& item ) { return static_cast<QObject*>( item.first ) == view; } );
    if ( entry != filteredViewsData_.end() ) {
        filteredViewsData_.erase( entry );
    }
    // Keyed by the QObject address, which destroyed() still reports.
    viewFilterSelections_.erase( view );
}

void CrawlerWidget::saveSplitterSizes() const
{
    LOG_INFO << "Saving default splitter size";
    auto& splitterConfig = Configuration::get();
    splitterConfig.setSplitterSizes( sizes() );
    splitterConfig.save();
}

void CrawlerWidget::changeFontSize( bool increase )
{
    auto& fontConfig = Configuration::get();

    auto fontInfo = QFontInfo( fontConfig.mainFont() );
    const auto availableSizes = FontUtils::availableFontSizes( fontInfo.family() );

    auto currentSize
        = std::find( availableSizes.cbegin(), availableSizes.cend(), fontInfo.pointSize() );
    if ( increase && currentSize != std::prev( availableSizes.cend() ) ) {
        currentSize = std::next( currentSize );
    }
    else if ( !increase && currentSize != availableSizes.begin() ) {
        currentSize = std::prev( currentSize );
    }

    if ( currentSize != availableSizes.cend() ) {
        QFont newFont{ fontInfo.family(), *currentSize };

        fontConfig.setMainFont( newFont );
        logMainView_->updateFont( newFont );
        filteredView_->updateFont( newFont );
    }
}

CommanderRequest CrawlerWidget::analysisSearchRequest( const CommanderRequest& draft ) const
{
    auto request = draft;
    const auto options = currentSearchOptions();
    request.beforeContext = options.contextBefore;
    request.afterContext = options.contextAfter;
    request.maxMatches = options.maxMatches;
    request.searchAutoRefresh = searchRefreshButton_->isChecked();
    request.searchKeepResults = keepSearchResultsButton_->isChecked();
    LOG_DEBUG << "Regex Lab apply preserves context=" << request.beforeContext << ","
              << request.afterContext << " refresh=" << request.searchAutoRefresh
              << " keep=" << request.searchKeepResults;
    return request;
}

bool CrawlerWidget::navigateToAnalysisResult( const SourceLocation& location )
{
    if ( !logData_ || !logMainView_ || !logData_->sourceSnapshot().accepts( location ) ) {
        LOG_DEBUG << "Regex Lab navigation rejected source=" << location.sourceId()
                  << " generation=" << location.generation();
        return false;
    }
    QPointer<LogMainView> view = logMainView_;
    view->selectAndDisplayLine( location.line() );
    if ( view ) view->setFocus();
    return !view.isNull();
}

void CrawlerWidget::connectAllFilteredViewSlots( FilteredView* view )
{
    view->setMatchedByColumnVisible( Configuration::get().filteredViewMatchedByColumn() );
    connect( view, &FilteredView::clearResultsRequested, this,
             [ this, view ] { clearResultsOf( view ); } );
    connect( view, &FilteredView::matchedByColumnToggled, this, [ this ]( bool visible ) {
        auto& config = Configuration::get();
        config.setFilteredViewMatchedByColumn( visible );
        config.save();
        for ( const auto& entry : filteredViewsData_ ) {
            entry.first->setMatchedByColumnVisible( visible );
        }
        filteredView_->setMatchedByColumnVisible( visible );
    } );
    // The width the user chose for the column is a setting that every filtered view, in every
    // tab, reads (FilteredView applies it to all of them); it is saved here.
    connect( view, &FilteredView::matchedByColumnResized, this,
             []( int ) { Configuration::get().save(); } );
    connect( view, &AbstractLogView::analyzeSelectionRequested, this, [ this, view ] {
        lastAnalysisView_ = view;
        Q_EMIT openRegexLabRequested();
    } );
    connect( view, &AbstractLogView::askAiRequested, this, [ this, view ] {
        lastAnalysisView_ = view;
        Q_EMIT askAiRequested();
    } );
    connect( view, &AbstractLogView::similarLinesRequested, this, [ this, view ] {
        lastAnalysisView_ = view;
        Q_EMIT similarLinesRequested();
    } );
    connect( view, &FilteredView::newSelection, view, [ view ]( auto ) { view->update(); } );

    connect( view, &FilteredView::newSelection, this, &CrawlerWidget::jumpToMatchingLine );

    connect( view, &FilteredView::markLines, this, &CrawlerWidget::markLinesFromFiltered );

    connect( view, &FilteredView::highlightersChange, this, &CrawlerWidget::applyConfiguration );

    connect( view, QOverload<const QString&>::of( &FilteredView::addToSearch ), this,
             &CrawlerWidget::addToSearch );

    connect( view, QOverload<const QString&>::of( &FilteredView::excludeFromSearch ), this,
             &CrawlerWidget::excludeFromSearch );

    connect( view, QOverload<const QString&>::of( &FilteredView::replaceSearch ), this,
             &CrawlerWidget::replaceSearch );

    connect( view, &FilteredView::mouseHoveredOverLine, this,
             &CrawlerWidget::mouseHoveredOverMatch );

    connect( view, &FilteredView::mouseLeftHoveringZone, overviewWidget_,
             &OverviewWidget::removeHighlight );

    connect( this, &CrawlerWidget::followSet, view, &FilteredView::followSet );

    connect( view, &FilteredView::followModeChanged, this, &CrawlerWidget::followModeChanged );

    connect( this, &CrawlerWidget::textWrapSet, view, &FilteredView::textWrapSet );

    connect( view, &FilteredView::activity, this, &CrawlerWidget::activityDetected );

    connect( view, &FilteredView::changeSearchLimits, this, &CrawlerWidget::setSearchLimits );

    connect( view, &FilteredView::saveDefaultSplitterSizes, this,
             &CrawlerWidget::saveSplitterSizes );

    connect( view, &FilteredView::changeFontSize, this, &CrawlerWidget::changeFontSize );

    connect( view, &FilteredView::clearSearchLimits, this, &CrawlerWidget::clearSearchLimits );

    connect( view, &AbstractLogView::addColorLabel, this,
             &CrawlerWidget::addColorLabelToSelection );

    connect( view, &AbstractLogView::sendSelectionToScratchpad, this,
             [ view, this ]() { Q_EMIT sendToScratchpad( view->getSelectedText() ); } );

    connect( view, &AbstractLogView::replaceScratchpadWithSelection, this,
             [ view, this ]() { Q_EMIT replaceDataInScratchpad( view->getSelectedText() ); } );

    connect( view, &AbstractLogView::sendSelectionToPreview, this,
             [ view, this ]( const QString& previewName ) {
                  Q_EMIT sendPreparedToPreview( preparedPreviewSelection( view ), previewName );
             } );
    connect( view, &AbstractLogView::linePreviewRequested, this,
             &CrawlerWidget::handleLinePreviewRequested, Qt::UniqueConnection );

    connect( view, &FilteredView::exitView, logMainView_,
             QOverload<>::of( &LogMainView::setFocus ) );

    connect( view, &AbstractLogView::clearColorLabels, this, &CrawlerWidget::clearColorLabels );

    connect( logMainView_, &LogMainView::exitView, view,
             QOverload<>::of( &FilteredView::setFocus ) );
}

void CrawlerWidget::registerShortcuts()
{
    LOG_INFO << "registering shortcuts for crawler widget";

    for ( auto& shortcut : shortcuts_ ) {
        shortcut.second->deleteLater();
    }

    shortcuts_.clear();

    const auto& config = Configuration::get();
    const auto& configuredShortcuts = config.shortcuts();

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerChangeVisibilityForward, [ this ]() {
            visibilityBox_->setCurrentIndex( ( visibilityBox_->currentIndex() + 1 )
                                             % visibilityBox_->count() );
        } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerEnableCaseMatching, [ this ]() { matchCaseButton_->toggle(); } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerEnableRegex, [ this ]() { useRegexpButton_->toggle(); } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerEnableInverseMatching, [ this ]() { inverseButton_->toggle(); } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerEnableRegexCombining, [ this ]() { booleanButton_->toggle(); } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerEnableAutoRefresh, [ this ]() { searchRefreshButton_->toggle(); } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerKeepResults, [ this ]() { keepSearchResultsButton_->toggle(); } );

    ShortcutAction::registerShortcut( configuredShortcuts, shortcuts_, this,
                                      Qt::WidgetWithChildrenShortcut,
                                      ShortcutAction::CrawlerChangeVisibilityBackward, [ this ]() {
                                          int nextIndex = visibilityBox_->currentIndex() - 1;
                                          if ( nextIndex < 0 ) {
                                              nextIndex = visibilityBox_->count() - 1;
                                          }
                                          visibilityBox_->setCurrentIndex( nextIndex );
                                      } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerChangeVisibilityToMarksAndMatches, [ this ]() {
            if ( visibilityBox_->count() > 0 ) {
                visibilityBox_->setCurrentIndex( 0 );
            }
        } );

    ShortcutAction::registerShortcut( configuredShortcuts, shortcuts_, this,
                                      Qt::WidgetWithChildrenShortcut,
                                      ShortcutAction::CrawlerChangeVisibilityToMarks, [ this ]() {
                                          if ( visibilityBox_->count() > 1 ) {
                                              visibilityBox_->setCurrentIndex( 1 );
                                          }
                                      } );

    ShortcutAction::registerShortcut( configuredShortcuts, shortcuts_, this,
                                      Qt::WidgetWithChildrenShortcut,
                                      ShortcutAction::CrawlerChangeVisibilityToMatches, [ this ]() {
                                          if ( visibilityBox_->count() > 2 ) {
                                              visibilityBox_->setCurrentIndex( 2 );
                                          }
                                      } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerIncreseTopViewSize, [ this ]() { changeTopViewSize( 1 ); } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::CrawlerDecreaseTopViewSize, [ this ]() { changeTopViewSize( -1 ); } );

    const auto exitSearchKeySequence = QKeySequence( QKeySequence::Cancel );
    ShortcutAction::registerShortcut( exitSearchKeySequence.toString(), shortcuts_, this,
                                      Qt::WidgetWithChildrenShortcut, [ this ]() {
                                          const auto activeView = this->activeView();
                                          if ( activeView ) {
                                              activeView->setFocus();
                                          }
                                      } );

    std::array<std::string, 9> colorLables = {
        ShortcutAction::LogViewAddColorLabel1, ShortcutAction::LogViewAddColorLabel2,
        ShortcutAction::LogViewAddColorLabel3, ShortcutAction::LogViewAddColorLabel4,
        ShortcutAction::LogViewAddColorLabel5, ShortcutAction::LogViewAddColorLabel6,
        ShortcutAction::LogViewAddColorLabel7, ShortcutAction::LogViewAddColorLabel8,
        ShortcutAction::LogViewAddColorLabel9,
    };

    for ( auto label = 0u; label < colorLables.size(); ++label ) {
        ShortcutAction::registerShortcut(
            configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
            colorLables[ label ], [ this, label ]() { addColorLabelToSelection( label ); } );
    }

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::LogViewAddNextColorLabel, [ this ]() { addNextColorLabelToSelection(); } );

    ShortcutAction::registerShortcut(
        configuredShortcuts, shortcuts_, this, Qt::WidgetWithChildrenShortcut,
        ShortcutAction::LogViewClearColorLabels, [ this ]() { clearColorLabels(); } );

    logMainView_->registerShortcuts();
    filteredView_->registerShortcuts();
}

void CrawlerWidget::loadIcons()
{
    searchRefreshButton_->setIcon( iconLoader_.load( "icons8-search-refresh" ) );
    useRegexpButton_->setIcon( iconLoader_.load( "regex" ) );
    inverseButton_->setIcon( iconLoader_.load( "icons8-not-equal" ) );
    booleanButton_->setIcon( iconLoader_.load( "icons8-venn-diagram" ) );
    clearButton_->setIcon( iconLoader_.load( "icons8-delete" ) );
    searchButton_->setIcon( iconLoader_.load( "icons8-search" ) );
    keepSearchResultsButton_->setIcon( iconLoader_.load( "icons8-lock" ) );
    matchCaseButton_->setIcon( iconLoader_.load( "icons8-font-size" ) );
    stopButton_->setIcon( iconLoader_.load( "icons8-close-window" ) );
}

void CrawlerWidget::restorePendingSearchExpression( bool lazySearchRestore )
{
    if ( !restoreSearchPending_ ) {
        return;
    }

    const auto restoredPattern = searchLineEdit_->currentText();
    const auto progressDetail
        = restoredPattern.isEmpty() ? tr( "<empty expression>" ) : restoredPattern.left( 96 );
    StartupProgress::advance( tr( "Restoring filter expression" ), progressDetail );

    const auto runRestore = [ this, restoredPattern ] {
        if ( !restoreSearchPending_ || searchLineEdit_->currentText() != restoredPattern ) {
            return;
        }

        replaceCurrentSearch( restoredPattern, true, true );
        restoreSearchPending_ = false;
        lazyRestoreSearchPending_ = false;
    };

    if ( lazySearchRestore ) {
        QTimer::singleShot( 0, this, runRestore );
    }
    else {
        runRestore();
    }
}

void CrawlerWidget::showSearchExpressionError( const QString& details )
{
    logFilteredData_->clearSearch();
    filteredView_->updateData();
    searchState_.resetState();
    startupFilterSearchInProgress_ = false;
    restoreSearchPending_ = false;
    lazyRestoreSearchPending_ = false;

    stopButton_->setEnabled( false );
    stopButton_->hide();
    searchButton_->show();
    clearButton_->show();

    QString errorMessage = tr( "Error in expression" );
    if ( !details.isEmpty() ) {
        errorMessage += ": ";
        errorMessage += details;
    }

    searchInfoLine_->setPalette( ErrorPalette );
    searchInfoLine_->setText( errorMessage );
    searchInfoLine_->show();
    lastSearchErrorText_ = errorMessage;

    logMainView_->setSearchPattern( {} );
    filteredView_->setSearchPattern( {} );
}

// Create a new search using the text passed, replace the currently
// used one and destroy the old one.
void CrawlerWidget::replaceCurrentSearch( const QString& searchText, bool forceFullScan,
                                          bool forceRecompile )
{
    try {
        LOG_INFO << "replacing current search with " << searchText;
        // Interrupt the search if it's ongoing
        logFilteredData_->interruptSearch();
        startupFilterSearchInProgress_ = false;

        // We have to wait for the last search update (100%)
        // before clearing/restarting to avoid having remaining results.

        nbMatches_ = 0_lcount;

        // Switch to "Marks and matches" view when in "Marks" view
        using VisibilityFlags = LogFilteredData::VisibilityFlags;
        if ( !filteredView_->visibility().testFlag( VisibilityFlags::Matches ) ) {
            visibilityBox_->setCurrentIndex( 0 );
        }

        searchStartLine_ = 0_lnum;
        searchEndLine_ = LineNumber( logData_->getNbLine().get() );

        // Update the match overview
        overview_.updateData( logData_->getNbLine() );

        if ( searchText.isEmpty() ) {
            logFilteredData_->clearSearch();
            filteredView_->setMatchLabeler( nullptr );
            filteredView_->updateData();
            searchState_.resetState();
            startupFilterSearchInProgress_ = false;
            lastSearchErrorText_.clear();
            printSearchInfoMessage();
            return;
        }

        // Constructs the regexp
        const auto searchOptions = currentSearchOptions();
        auto regexpPattern = RegularExpressionPattern(
            searchText, matchCaseButton_->isChecked(), inverseButton_->isChecked(),
            booleanButton_->isChecked(), !useRegexpButton_->isChecked(), currentMatchMode() );
        if ( StartupProgress::isActive() ) {
            const auto detail
                = searchText.isEmpty() ? tr( "<empty expression>" ) : searchText.left( 96 );
            StartupProgress::advance( tr( "Compiling filter expression" ), detail );
        }

        const bool samePatternAsCurrent
            = !forceRecompile && logFilteredData_->hasCurrentRegexp()
              && logFilteredData_->fullScanCompleted()
              && logFilteredData_->currentRegexp() == regexpPattern
              && logFilteredData_->currentSearchOptions() == searchOptions;

        if ( samePatternAsCurrent ) {
            stopButton_->setEnabled( true );
            stopButton_->show();
            clearButton_->hide();
            searchButton_->hide();
            startupFilterSearchInProgress_ = true;

            if ( forceFullScan ) {
                LOG_INFO
                    << "Pattern unchanged, forcing full refresh while reusing compiled expression";
                logFilteredData_->runSearch( regexpPattern, searchStartLine_, searchEndLine_,
                                             searchOptions );
            }
            else {
                LOG_INFO << "Pattern unchanged, reusing compiled expression and issuing "
                            "incremental refresh";
                logFilteredData_->updateSearch( searchStartLine_, searchEndLine_ );
            }

            searchState_.startSearch();
            searchInfoLine_->hide();
            logMainView_->setSearchPattern( regexpPattern );
            filteredView_->setSearchPattern( regexpPattern );
            filteredView_->setMatchLabeler(
                makeMatchLabeler( filteredView_, searchText, regexpPattern ) );
            return;
        }

        // Clear and recompute the content of the filtered window only when expression changed.
        logFilteredData_->clearSearch();
        filteredView_->updateData();

        LOG_INFO << "Starting search for pattern " << regexpPattern.pattern << " range ["
                 << searchStartLine_ << ", " << searchEndLine_
                 << "] mode=" << matchModeName( regexpPattern.matchMode )
                 << " context before=" << searchOptions.contextBefore
                 << " after=" << searchOptions.contextAfter << " max="
                 << ( searchOptions.maxMatches ? QString::number( *searchOptions.maxMatches )
                                               : QStringLiteral( "unlimited" ) );

        stopButton_->setEnabled( true );
        stopButton_->show();
        clearButton_->hide();
        searchButton_->hide();
        startupFilterSearchInProgress_ = true;

        logFilteredData_->runSearch( regexpPattern, searchStartLine_, searchEndLine_,
                                     searchOptions );

        searchState_.startSearch();
        searchInfoLine_->hide();
        logMainView_->setSearchPattern( regexpPattern );
        filteredView_->setSearchPattern( regexpPattern );
        filteredView_->setMatchLabeler(
            makeMatchLabeler( filteredView_, searchText, regexpPattern ) );
    } catch ( const std::exception& e ) {
        LOG_ERROR << "Search update failed: " << e.what();
        startupFilterSearchInProgress_ = false;
        showSearchExpressionError( QString::fromLocal8Bit( e.what() ) );
    } catch ( ... ) {
        LOG_ERROR << "Search update failed with unknown exception";
        startupFilterSearchInProgress_ = false;
        showSearchExpressionError( tr( "unknown error" ) );
    }
}

// Updates the content of the drop down list for the saved searches,
// called when the SavedSearch has been changed.
void CrawlerWidget::updateSearchCombo()
{
    const QString text = searchLineEdit_->lineEdit()->text();
    searchLineEdit_->clear();

    auto searchHistory = savedSearches_->recentSearches();

    searchLineEdit_->addItems( searchHistory );
    // In case we had something that wasn't added to the list (blank...):
    searchLineEdit_->lineEdit()->setText( text );

    searchLineCompleter_->setModel( new QStringListModel( searchHistory, searchLineCompleter_ ) );
}

// Print the search info message.
void CrawlerWidget::printSearchInfoMessage( LinesCount nbMatches )
{
    QString text;

    switch ( searchState_.getState() ) {
    case SearchState::NoSearch:
        // Blank text is fine
        break;
    case SearchState::Static:
    case SearchState::Autorefreshing:
        // Some languages translate the plural the same as the singular, so use the full string
        text = nbMatches.get() > 1 ? tr( "%1 matches found" ).arg( nbMatches.get() )
                                   : tr( "%1 match found" ).arg( nbMatches.get() );
        break;
    case SearchState::FileTruncated:
    case SearchState::TruncatedAutorefreshing:
        text = tr( "File truncated on disk" );
        break;
    }

    if ( logFilteredData_->limitReached() ) {
        text += text.isEmpty() ? tr( "Match limit reached; auto-refresh suspended" )
                               : tr( " — match limit reached; auto-refresh suspended" );
    }

    searchInfoLine_->setPalette( searchInfoLineDefaultPalette_ );
    searchInfoLine_->setText( text );
    searchInfoLine_->setVisible( !text.isEmpty() );
    lastSearchErrorText_.clear();
}

// Change the data status and, if needed, advise upstream.
void CrawlerWidget::changeDataStatus( DataStatus status )
{
    if ( ( status != dataStatus_ )
         && ( !( dataStatus_ == DataStatus::NEW_FILTERED_DATA
                 && status == DataStatus::NEW_DATA ) ) ) {
        dataStatus_ = status;
        Q_EMIT dataStatusChanged( dataStatus_ );
    }
}

// Determine the right encoding and set the views.
void CrawlerWidget::updateEncoding()
{
    const QTextCodec* textCodec = [ this ]() {
        QTextCodec* codec = nullptr;
        if ( !encodingMib_ ) {
            codec = logData_->getDetectedEncoding();
        }
        else {
            codec = QTextCodec::codecForMib( *encodingMib_ );
        }
        return codec ? codec : QTextCodec::codecForLocale();
    }();

    QString encodingPrefix = encodingMib_ ? tr( "Displayed as %1" ) : tr( "Detected as %1" );
    encodingText_ = encodingPrefix.arg( textCodec->name().constData() );

    logData_->interruptLoading();

    logData_->setDisplayEncoding( textCodec->name().constData() );
    logMainView_->forceRefresh();
    logFilteredData_->setDisplayEncoding( textCodec->name().constData() );
    filteredView_->forceRefresh();
}

// Change the respective size of the two views
void CrawlerWidget::changeTopViewSize( int32_t delta )
{
    int min, max;
    getRange( 1, &min, &max );
    LOG_DEBUG << "CrawlerWidget::changeTopViewSize " << sizes().at( 0 ) << " " << min << " " << max;
    moveSplitter( closestLegalPosition( sizes().at( 0 ) + ( delta * 10 ), 1 ), 1 );
    LOG_DEBUG << "CrawlerWidget::changeTopViewSize " << sizes().at( 0 );
}

void CrawlerWidget::addColorLabelToSelection( size_t label )
{
    updateColorLabels( colorLabelsManager_.setColorLabel( label, getSelectedText() ) );
}

void CrawlerWidget::addNextColorLabelToSelection()
{
    updateColorLabels( colorLabelsManager_.setNextColorLabel( getSelectedText() ) );
}

void CrawlerWidget::clearColorLabels()
{
    updateColorLabels( colorLabelsManager_.clear() );
}

void CrawlerWidget::updateColorLabels(
    const ColorLabelsManager::QuickHighlightersCollection& labels )
{
    logMainView_->setQuickHighlighters( labels );
    filteredView_->setQuickHighlighters( labels );
}

//
// SearchState implementation
//
void CrawlerWidget::SearchState::resetState()
{
    state_ = NoSearch;
}

void CrawlerWidget::SearchState::setAutorefresh( bool refresh )
{
    autoRefreshRequested_ = refresh;

    if ( refresh ) {
        if ( state_ == Static )
            state_ = Autorefreshing;
        /*
        else if ( state_ == FileTruncated )
            state_ = TruncatedAutorefreshing;
        */
    }
    else {
        if ( state_ == Autorefreshing )
            state_ = Static;
        else if ( state_ == TruncatedAutorefreshing )
            state_ = FileTruncated;
    }
}

void CrawlerWidget::SearchState::truncateFile()
{
    if ( state_ == Autorefreshing || state_ == TruncatedAutorefreshing ) {
        state_ = TruncatedAutorefreshing;
    }
    else {
        state_ = FileTruncated;
    }
}

void CrawlerWidget::SearchState::changeExpression()
{
    if ( state_ == Autorefreshing )
        state_ = Static;
}

void CrawlerWidget::SearchState::stopSearch()
{
    if ( state_ == Autorefreshing )
        state_ = Static;
}

void CrawlerWidget::SearchState::startSearch()
{
    if ( autoRefreshRequested_ )
        state_ = Autorefreshing;
    else
        state_ = Static;
}

/*
 * CrawlerWidgetContext
 */
CrawlerWidgetContext::CrawlerWidgetContext( const QString& string )
{
    if ( string.startsWith( '{' ) ) {
        loadFromJson( string );
    }
    else {
        loadFromString( string );
    }
}

void CrawlerWidgetContext::loadFromString( const QString& string )
{
    QRegularExpression regex( "S(\\d+):(\\d+)" );
    QRegularExpressionMatch match = regex.match( string );
    if ( match.hasMatch() ) {
        sizes_ = { match.captured( 1 ).toInt(), match.captured( 2 ).toInt() };
        LOG_DEBUG << "sizes_: " << sizes_[ 0 ] << " " << sizes_[ 1 ];
    }
    else {
        LOG_WARNING << "Unrecognised view size: " << string.toLocal8Bit().data();

        // Default values;
        sizes_ = { 400, 100 };
    }

    QRegularExpression case_refresh_regex( "IC(\\d+):AR(\\d+)" );
    match = case_refresh_regex.match( string );
    if ( match.hasMatch() ) {
        ignoreCase_ = ( match.captured( 1 ).toInt() == 1 );
        autoRefresh_ = ( match.captured( 2 ).toInt() == 1 );

        LOG_DEBUG << "ignore_case_: " << ignoreCase_ << " auto_refresh_: " << autoRefresh_;
    }
    else {
        LOG_WARNING << "Unrecognised case/refresh: " << string.toLocal8Bit().data();
        ignoreCase_ = false;
        autoRefresh_ = false;
    }

    QRegularExpression follow_regex( "AR(\\d+):FF(\\d+)" );
    match = follow_regex.match( string );
    if ( match.hasMatch() ) {
        followFile_ = ( match.captured( 2 ).toInt() == 1 );

        LOG_DEBUG << "follow_file_: " << followFile_;
    }
    else {
        LOG_WARNING << "Unrecognised follow file " << string.toLocal8Bit().data();
        followFile_ = false;
    }

    useRegexp_ = Configuration::get().mainRegexpType() == SearchRegexpType::ExtendedRegexp;
    searchPattern_.clear();
}

void CrawlerWidgetContext::loadFromJson( const QString& json )
{
    const auto properties = QJsonDocument::fromJson( json.toLatin1() ).toVariant().toMap();

    if ( properties.contains( "S" ) ) {
        const auto sizes = properties.value( "S" ).toList();
        for ( const auto& s : sizes ) {
            sizes_.append( s.toInt() );
        }
    }

    if ( sizes_.size() < 2 ) {
        sizes_ = { 400, 100 };
    }

    ignoreCase_ = properties.value( "IC" ).toBool();
    autoRefresh_ = properties.value( "AR" ).toBool();
    followFile_ = properties.value( "FF" ).toBool();
    if ( properties.contains( "RE" ) ) {
        useRegexp_ = properties.value( "RE" ).toBool();
    }
    else {
        useRegexp_ = Configuration::get().mainRegexpType() == SearchRegexpType::ExtendedRegexp;
    }

    if ( properties.contains( "IR" ) ) {
        inverseRegexp_ = properties.value( "IR" ).toBool();
    }
    else {
        inverseRegexp_ = false;
    }

    if ( properties.contains( "BC" ) ) {
        useBooleanCombination_ = properties.value( "BC" ).toBool();
    }
    else {
        useBooleanCombination_ = false;
    }

    matchMode_ = matchModeFromString( properties.value( "MM" ).toString() );
    bool contextBeforeOk = false;
    const auto contextBefore = properties.value( "CB" ).toULongLong( &contextBeforeOk );
    if ( contextBeforeOk ) {
        searchOptions_.contextBefore = contextBefore;
    }
    bool contextAfterOk = false;
    const auto contextAfter = properties.value( "CA" ).toULongLong( &contextAfterOk );
    if ( contextAfterOk ) {
        searchOptions_.contextAfter = contextAfter;
    }
    if ( properties.contains( "ML" ) ) {
        bool maxMatchesOk = false;
        const auto maxMatches = properties.value( "ML" ).toULongLong( &maxMatchesOk );
        if ( maxMatchesOk ) {
            searchOptions_.maxMatches = maxMatches;
        }
    }

    if ( properties.contains( "M" ) ) {
        const auto marks = properties.value( "M" ).toList();
        for ( const auto& m : marks ) {
            marks_.append( m.toUInt() );
        }
    }

    searchPattern_ = properties.value( "SP" ).toString();
    sourceFormat_ = properties.value( "FMT" );
}

QString CrawlerWidgetContext::toString() const
{
    const auto toVariantList = []( const auto& list ) -> QVariantList {
        QVariantList variantList;
        for ( const auto& item : list ) {
            variantList.append( static_cast<qulonglong>( item ) );
        }
        return variantList;
    };

    QVariantMap properies;

    properies[ "S" ] = toVariantList( sizes_ );
    properies[ "IC" ] = ignoreCase_;
    properies[ "AR" ] = autoRefresh_;
    properies[ "FF" ] = followFile_;
    properies[ "RE" ] = useRegexp_;
    properies[ "IR" ] = inverseRegexp_;
    properies[ "BC" ] = useBooleanCombination_;
    properies[ "MM" ] = matchModeToString( matchMode_ );
    properies[ "CB" ] = QVariant::fromValue( searchOptions_.contextBefore );
    properies[ "CA" ] = QVariant::fromValue( searchOptions_.contextAfter );
    if ( searchOptions_.maxMatches ) {
        properies[ "ML" ] = QVariant::fromValue( *searchOptions_.maxMatches );
    }
    properies[ "M" ] = toVariantList( marks_ );
    properies[ "SP" ] = searchPattern_;
    if ( sourceFormat_.isValid() ) {
        properies[ "FMT" ] = sourceFormat_;
    }

    return QJsonDocument::fromVariant( properies ).toJson( QJsonDocument::Compact );
}
