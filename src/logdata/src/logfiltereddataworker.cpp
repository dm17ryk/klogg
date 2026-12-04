/*
 * Copyright (C) 2009, 2010 Nicolas Bonnefon and other contributors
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

#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <memory>
#include <utility>

#include <QPointer>
#include <QThread>

#include <robin_hood.h>
#include <tbb/flow_graph.h>
#include <vector>

#include "configuration.h"
#include "crashdumps.h"
#include "diagnostics.h"
#include "dispatch_to.h"
#include "linetypes.h"
#include "log.h"
#include "progress.h"
#include "runnable_lambda.h"

#include "logdata.h"
#include "regularexpression.h"

#include "logfiltereddataworker.h"
#include "synchronization.h"

namespace {
struct PartialSearchResults {
    PartialSearchResults() = default;

    PartialSearchResults( const PartialSearchResults& ) = delete;
    PartialSearchResults( PartialSearchResults&& ) = default;
    PartialSearchResults& operator=( const PartialSearchResults& ) = delete;
    PartialSearchResults& operator=( PartialSearchResults&& ) = default;

    SearchResultArray matchingLines;
    LineLength maxLength;

    LineNumber chunkStart;
    LinesCount processedLines;
    uint64_t sequence = 0;
};

struct SearchBlockData {
    SearchBlockData() = default;
    SearchBlockData( LineNumber start, LogData::RawLines blockLines, uint64_t blockSequence )
        : chunkStart( start )
        , lines( std::move( blockLines ) )
        , sequence( blockSequence )
    {
    }

    SearchBlockData( const SearchBlockData& ) = delete;
    SearchBlockData( SearchBlockData&& ) = default;

    SearchBlockData& operator=( const SearchBlockData& ) = delete;
    SearchBlockData& operator=( SearchBlockData&& ) = default;

    LineNumber chunkStart;
    LogData::RawLines lines;
    uint64_t sequence = 0;
};

PartialSearchResults filterLines( const PatternMatcher& matcher, const LogData::RawLines& rawLines,
                                  LineNumber chunkStart, uint64_t sequence )
{
    LOG_DEBUG << "Filter lines at " << chunkStart;
    PartialSearchResults results;
    results.chunkStart = chunkStart;
    results.processedLines = LinesCount{ rawLines.endOfLines.size() };
    results.sequence = sequence;

    const auto& lines = rawLines.buildUtf8View();

    for ( auto offset = 0u; offset < lines.size(); ++offset ) {
        const auto& line = lines[ offset ];

        const auto hasMatch = matcher.hasMatch( line );

        if ( hasMatch ) {
            results.maxLength = qMax( results.maxLength, getUntabifiedLength( line ) );
            const auto lineNumber = chunkStart + LinesCount{ offset };
            results.matchingLines.add( lineNumber.get() );

            // LOG_INFO << "Match at " << lineNumber << ": " << line;
        }
    }
    return results;
}

} // namespace

SearchResults SearchData::takeCurrentResults() const
{
    UniqueLock lock( dataMutex_ );
    return SearchResults{ std::exchange( newMatches_, {} ), maxLength_, nbLinesProcessed_,
                          limitReached_ };
}

void SearchData::addAll( LineLength length, const SearchResultArray& matches,
                         LinesCount matchedLines, LinesCount processedLines )
{
    UniqueLock lock( dataMutex_ );

    maxLength_ = qMax( maxLength_, length );
    nbLinesProcessed_ = qMax( nbLinesProcessed_, processedLines );
    nbMatches_ += matchedLines;

    newMatches_ |= matches;
}

void SearchData::markLimitReached()
{
    UniqueLock lock( dataMutex_ );
    limitReached_ = true;
}

LinesCount SearchData::getNbMatches() const
{
    SharedLock lock( dataMutex_ );
    return nbMatches_;
}

LineNumber SearchData::getLastProcessedLine() const
{
    SharedLock lock( dataMutex_ );
    return LineNumber{ nbLinesProcessed_.get() };
}

void SearchData::deleteMatch( LineNumber line )
{
    UniqueLock lock( dataMutex_ );
    matches_.remove( line.get() );
}

LineNumber SearchData::getFirstCountedLine() const
{
    SharedLock lock( dataMutex_ );
    return firstCountedLine_;
}

void SearchData::restartFrom( LineNumber firstLine )
{
    UniqueLock lock( dataMutex_ );
    // An interrupted parallel scan may have finished chunks past others it dropped: the next
    // update scans everything from `firstLine` again instead of trusting that position.
    nbLinesProcessed_ = LinesCount( firstLine.get() );
    nbMatches_ = LinesCount( 0 );
    newMatches_ = {};
    firstCountedLine_ = firstLine;
    limitReached_ = false;
}

void SearchData::clear()
{
    UniqueLock locker( dataMutex_ );

    maxLength_ = LineLength( 0 );
    nbLinesProcessed_ = LinesCount( 0 );
    nbMatches_ = LinesCount( 0 );
    firstCountedLine_ = 0_lnum;
    matches_ = {};
    newMatches_ = {};
    limitReached_ = false;
}

LogFilteredDataWorker::LogFilteredDataWorker( const LogData& sourceLogData )
    : sourceLogData_( sourceLogData )
    , interruptRequested_( std::make_shared<AtomicFlag>() )
{
    operationsPool_.setMaxThreadCount( 1 );
}

LogFilteredDataWorker::~LogFilteredDataWorker() noexcept
{
    try {
        interrupt();
        ScopedLock locker( operationsMutex_ );
        operationsPool_.waitForDone();
        LOG_INFO << "LogFilteredDataWorker shutdown";
    } catch ( const std::exception& e ) {
        LOG_ERROR << "Failed to destroy LogFilteredDataWorker: " << e.what();
    }
}

void LogFilteredDataWorker::connectSignalsAndRun( SearchOperation* operationRequested )
{
    const auto requestedGeneration = operationRequested->searchGeneration();
    LOG_DEBUG << "Connecting search operation signals for generation " << requestedGeneration;

    const QPointer<LogFilteredDataWorker> worker( this );
    const auto progressConnection = connect(
        operationRequested, &SearchOperation::searchProgressed, operationRequested,
        [ worker ]( LinesCount nbMatches, int percent, LineNumber initialLine,
                    uint64_t searchGeneration ) {
            if ( !worker ) {
                LOG_DEBUG << "Dropping search progress for destroyed worker, generation "
                          << searchGeneration;
                return;
            }

            QMetaObject::invokeMethod(
                worker,
                [ worker, nbMatches, percent, initialLine, searchGeneration ] {
                    if ( !worker ) {
                        LOG_DEBUG
                            << "Skipping queued search progress for destroyed worker, generation "
                            << searchGeneration;
                        return;
                    }
                    Q_EMIT worker->searchProgressed( nbMatches, percent, initialLine,
                                                     searchGeneration );
                },
                Qt::QueuedConnection );
        },
        Qt::DirectConnection );
    const auto failedConnection = connect(
        operationRequested, &SearchOperation::searchFailed, operationRequested,
        [ worker ]( QString errorMessage, uint64_t searchGeneration ) {
            if ( !worker ) {
                LOG_DEBUG << "Dropping search failure for destroyed worker, generation "
                          << searchGeneration;
                return;
            }

            QMetaObject::invokeMethod(
                worker,
                [ worker, errorMessage = std::move( errorMessage ), searchGeneration ] {
                    if ( !worker ) {
                        LOG_DEBUG
                            << "Skipping queued search failure for destroyed worker, generation "
                            << searchGeneration;
                        return;
                    }
                    Q_EMIT worker->searchFailed( errorMessage, searchGeneration );
                },
                Qt::QueuedConnection );
        },
        Qt::DirectConnection );

    LOG_DEBUG << "Running search operation for generation " << requestedGeneration;
    operationRequested->run( searchData_ );
    LOG_DEBUG << "Search operation returned for generation " << requestedGeneration;

    const auto compiledRegexp = operationRequested->compiledRegexp();
    if ( compiledRegexp && compiledRegexp->isValid() ) {
        LOG_DEBUG << "Remembering compiled search expression for generation "
                  << requestedGeneration;
        rememberCompiledRegexp( operationRequested->regexp(), compiledRegexp );
    }
    else {
        LOG_DEBUG << "Clearing compiled search expression for generation " << requestedGeneration;
        clearCompiledRegexp( operationRequested->regexp() );
    }

    LOG_DEBUG << "Posting deterministic search finish for generation " << requestedGeneration;
    QMetaObject::invokeMethod(
        this,
        [ worker, searchGeneration = requestedGeneration ] {
            if ( !worker ) {
                LOG_DEBUG << "Skipping queued search finish for destroyed worker, generation "
                          << searchGeneration;
                return;
            }
            Q_EMIT worker->searchFinished( searchGeneration );
        },
        Qt::QueuedConnection );

    // Only sever the connections we created above; leave any other connections
    // (e.g. ones made by callers/tests) untouched.
    QObject::disconnect( progressConnection );
    QObject::disconnect( failedConnection );
}

std::shared_ptr<AtomicFlag> LogFilteredDataWorker::beginOperation()
{
    if ( interruptRequested_ ) {
        interruptRequested_->set();
    }

    interruptRequested_ = std::make_shared<AtomicFlag>();
    return interruptRequested_;
}

std::shared_ptr<RegularExpression>
LogFilteredDataWorker::compiledRegexpFor( const RegularExpressionPattern& regExp,
                                          const std::shared_ptr<RegularExpression>& suppliedRegexp )
{
    if ( suppliedRegexp ) {
        if ( suppliedRegexp->isValid() ) {
            rememberCompiledRegexp( regExp, suppliedRegexp );
        }
        return suppliedRegexp;
    }

    ScopedLock locker( compiledRegexpMutex_ );
    if ( cachedCompiledRegExp_ && cachedCompiledRegExp_->isValid()
         && cachedRegExpPattern_ == regExp ) {
        LOG_DEBUG << "Reusing worker cached search expression";
        return cachedCompiledRegExp_;
    }

    return {};
}

void LogFilteredDataWorker::rememberCompiledRegexp(
    const RegularExpressionPattern& regExp,
    const std::shared_ptr<RegularExpression>& compiledRegexp )
{
    ScopedLock locker( compiledRegexpMutex_ );
    cachedRegExpPattern_ = regExp;
    cachedCompiledRegExp_ = compiledRegexp;
}

void LogFilteredDataWorker::clearCompiledRegexp( const RegularExpressionPattern& regExp )
{
    ScopedLock locker( compiledRegexpMutex_ );
    if ( cachedRegExpPattern_ == regExp ) {
        cachedRegExpPattern_ = {};
        cachedCompiledRegExp_.reset();
    }
}

void LogFilteredDataWorker::search( const RegularExpressionPattern& regExp,
                                    std::shared_ptr<RegularExpression> compiledRegexp,
                                    LineNumber startLine, LineNumber endLine,
                                    uint64_t searchGeneration, SearchOptions options )
{
    ScopedLock locker( operationsMutex_ );
    auto operationInterrupt = beginOperation();

    LOG_INFO << "Search requested";
    operationsPool_.start( createRunnable( [ this, regExp, compiledRegexp, startLine, endLine,
                                             searchGeneration, operationInterrupt,
                                             options = std::move( options ) ] {
        auto operationRequested = std::make_unique<FullSearchOperation>(
            sourceLogData_, operationInterrupt, regExp, compiledRegexpFor( regExp, compiledRegexp ),
            startLine, endLine, searchGeneration, options );
        connectSignalsAndRun( operationRequested.get() );
    } ) );
}

void LogFilteredDataWorker::updateSearch( const RegularExpressionPattern& regExp,
                                          std::shared_ptr<RegularExpression> compiledRegexp,
                                          LineNumber startLine, LineNumber endLine,
                                          LineNumber position, uint64_t searchGeneration,
                                          SearchOptions options )
{
    ScopedLock locker( operationsMutex_ );
    auto operationInterrupt = beginOperation();

    LOG_INFO << "Search update requested from " << position.get();

    operationsPool_.start( createRunnable( [ this, regExp, compiledRegexp, startLine, endLine,
                                             position, searchGeneration, operationInterrupt,
                                             options = std::move( options ) ] {
        auto operationRequested = std::make_unique<UpdateSearchOperation>(
            sourceLogData_, operationInterrupt, regExp, compiledRegexpFor( regExp, compiledRegexp ),
            startLine, endLine, position, searchGeneration, options );
        connectSignalsAndRun( operationRequested.get() );
    } ) );
}

void LogFilteredDataWorker::interrupt()
{
    LOG_INFO << "Search interruption requested";
    ScopedLock locker( operationsMutex_ );
    if ( interruptRequested_ ) {
        interruptRequested_->set();
    }
}

void LogFilteredDataWorker::restartFrom( LineNumber firstLine )
{
    ScopedLock locker( operationsMutex_ );
    LOG_INFO << "Search restart requested from line " << firstLine;
    // The single operations thread runs this after the (interrupted) operation in progress, so
    // that operation cannot add matches or progress to the restarted search.
    operationsPool_.start( createRunnable( [ this, firstLine ] {
        searchData_.restartFrom( firstLine );
        LOG_DEBUG << "Search restarted from line " << firstLine;
    } ) );
}

// This will do an atomic copy of the object
SearchResults LogFilteredDataWorker::getSearchResults() const
{
    return searchData_.takeCurrentResults();
}

//
// Operations implementation
//

SearchOperation::SearchOperation( const LogData& sourceLogData,
                                  std::shared_ptr<AtomicFlag> interruptRequested,
                                  const RegularExpressionPattern& regExp,
                                  std::shared_ptr<RegularExpression> compiledRegexp,
                                  LineNumber startLine, LineNumber endLine,
                                  uint64_t searchGeneration, SearchOptions options )

    : interruptRequested_( std::move( interruptRequested ) )
    , regexp_( regExp )
    , compiledRegexp_( std::move( compiledRegexp ) )
    , sourceLogData_( sourceLogData )
    , startLine_( startLine )
    , endLine_( endLine )
    , searchGeneration_( searchGeneration )
    , options_( std::move( options ) )

{
}

void SearchOperation::reportSearchFailure( const QString& operation, const QString& error ) const
{
    // R06b: first, before anything here can throw and catch on this thread. Called in the catch
    // block, so this thread's latest throw is the one that failed.
    auto throwStack = cilogg::diagnostics::currentThrowStack();
    LOG_ERROR << error;
    QVariantMap details{ { QStringLiteral( "pattern" ), regexp_.pattern },
                         { QStringLiteral( "fileBytes" ), sourceLogData_.getFileSize() },
                         { QStringLiteral( "startLine" ), static_cast<qint64>( startLine_.get() ) },
                         { QStringLiteral( "endLine" ), static_cast<qint64>( endLine_.get() ) },
                         { QStringLiteral( "thread" ), QThread::currentThread()->objectName() } };
    cilogg::diagnostics::ReportRequest request;
    request.kind = QStringLiteral( "exception" );
    request.operation = operation;
    request.error = error;
    request.filePath = sourceLogData_.getFileName();
    request.details = std::move( details );
    request.throwStack = std::move( throwStack );
    request.processDump = true;
    dispatchToMainThread( [ request ]() { cilogg::diagnostics::reportException( request ); } );
}

void SearchOperation::doSearch( SearchData& searchData, LineNumber initialLine )
{
    const bool isCappedSearch = options_.maxMatches.has_value();
    LOG_INFO << "Search execution mode=" << ( isCappedSearch ? "capped" : "unlimited" )
             << ", max matches="
             << ( isCappedSearch ? QString::number( *options_.maxMatches )
                                 : QStringLiteral( "unlimited" ) );

    if ( options_.maxMatches == std::optional<uint64_t>{ 0 } ) {
        LOG_INFO << "Maximum match count is zero; completing without scanning";
        searchData.markLimitReached();
        LOG_DEBUG << "Deferring terminal progress for zero-match search to worker finish";
        Q_EMIT searchFinished( searchGeneration_ );
        return;
    }

    if ( !compiledRegexp_ ) {
        compiledRegexp_ = std::make_shared<RegularExpression>( regexp_ );
    }

    if ( !compiledRegexp_->isValid() ) {
        LOG_WARNING << "Skipping search: invalid expression " << compiledRegexp_->errorString();
        Q_EMIT searchFailed( compiledRegexp_->errorString(), searchGeneration_ );
        LOG_DEBUG << "Skipping terminal progress for invalid search; failure is terminal";
        Q_EMIT searchFinished( searchGeneration_ );
        return;
    }

    const auto nbSourceLines = sourceLogData_.getNbLine();

    LOG_INFO << "Searching from line " << initialLine << " to " << nbSourceLines;

    using namespace std::chrono;
    high_resolution_clock::time_point t1 = high_resolution_clock::now();

    const auto& config = Configuration::get();
    const auto matchingThreadsCount = static_cast<uint32_t>( [ &config ]() {
        if ( !config.useParallelSearch() ) {
            return 1;
        }
        const auto configuredThreadPoolSize = config.searchThreadPoolSize();
        return qMax( 1, configuredThreadPoolSize == 0 ? tbb::info::default_concurrency()
                                                      : configuredThreadPoolSize );
    }() );

    LOG_INFO << "Using " << matchingThreadsCount << " matching threads";

    tbb::flow::graph searchGraph;

    if ( initialLine < startLine_ ) {
        initialLine = startLine_;
    }

    const auto endLine = qMin( LineNumber( nbSourceLines.get() ), endLine_ );
    const auto nbLinesInChunk = LinesCount(
        static_cast<LinesCount::UnderlyingType>( config.searchReadBufferSizeLines() ) );

    std::chrono::microseconds fileReadingDuration{ 0 };

    using BlockDataType = std::shared_ptr<SearchBlockData>;
    using BlockResultsType = std::shared_ptr<PartialSearchResults>;
    auto blockPrefetcher
        = tbb::flow::limiter_node<BlockDataType>( searchGraph, matchingThreadsCount * 3 );

    auto lineBlocksQueue = tbb::flow::buffer_node<BlockDataType>( searchGraph );

    using RegexMatcherNode
        = tbb::flow::function_node<BlockDataType, BlockResultsType, tbb::flow::rejecting>;

    using PatternMatcherPtr = std::unique_ptr<PatternMatcher>;
    using MatcherContext = std::tuple<PatternMatcherPtr, microseconds, RegexMatcherNode>;

    klogg::vector<MatcherContext> regexMatchers;
    regexMatchers.reserve( matchingThreadsCount );
    for ( auto index = 0u; index < matchingThreadsCount; ++index ) {
        auto matcher = compiledRegexp_->createMatcher();
        if ( !matcher ) {
            LOG_ERROR << "Skipping search: failed to create matcher #" << index;
            Q_EMIT searchFailed( tr( "failed to create matcher" ), searchGeneration_ );
            LOG_DEBUG << "Skipping terminal progress for matcher creation failure; failure is terminal";
            Q_EMIT searchFinished( searchGeneration_ );
            return;
        }

        regexMatchers.emplace_back(
            std::move( matcher ), microseconds{ 0 },
            RegexMatcherNode(
                searchGraph, 1, [ &regexMatchers, index, this ]( const BlockDataType& blockData ) {
                    auto searchResults = std::make_shared<PartialSearchResults>();

                    if ( *interruptRequested_ ) {
                        LOG_INFO << "Matcher " << index << " interrupted";
                        searchResults->chunkStart = blockData->chunkStart;
                        searchResults->processedLines
                            = LinesCount{ blockData->lines.endOfLines.size() };
                        searchResults->sequence = blockData->sequence;
                        return searchResults;
                    }

                    const auto& matcherPtr
                        = std::get<PatternMatcherPtr>( regexMatchers.at( index ) );
                    const auto matchStartTime = high_resolution_clock::now();

                    *searchResults = filterLines( *matcherPtr, blockData->lines,
                                                  blockData->chunkStart, blockData->sequence );

                    const auto matchEndTime = high_resolution_clock::now();

                    microseconds& matchDuration
                        = std::get<microseconds>( regexMatchers.at( index ) );
                    matchDuration += duration_cast<microseconds>( matchEndTime - matchStartTime );
                    LOG_DEBUG << "Searcher " << index << " block " << blockData->chunkStart
                              << " sending matches " << searchResults->matchingLines.cardinality();
                    return searchResults;
                } ) );
    }

    auto resultsQueue = tbb::flow::buffer_node<BlockResultsType>( searchGraph );
    std::unique_ptr<tbb::flow::sequencer_node<BlockResultsType>> resultsSequencer;
    if ( isCappedSearch ) {
        LOG_DEBUG << "Enabling ordered result sequencing for deterministic max-count search";
        resultsSequencer = std::make_unique<tbb::flow::sequencer_node<BlockResultsType>>(
            searchGraph, []( const BlockResultsType& results ) -> size_t {
                return results ? static_cast<size_t>( results->sequence ) : 0u;
            } );
    }

    const auto totalLines = endLine - initialLine;
    LinesCount totalProcessedLines = 0_lcount;
    LineLength maxLength = 0_length;
    LinesCount nbMatches = searchData.getNbMatches();
    // The results before this line were cleared: an update that re-reads the last cleared line
    // neither reports nor counts its match.
    const auto firstCountedLine = searchData.getFirstCountedLine();
    auto reportedMatches = nbMatches;
    int reportedPercentage = 0;

    std::chrono::microseconds matchCombiningDuration{ 0 };
    std::atomic_bool matchLimitReached{ false };

    auto matchProcessor
        = tbb::flow::function_node<BlockResultsType, tbb::flow::continue_msg, tbb::flow::rejecting>(
            searchGraph, 1, [ & ]( const BlockResultsType& matchResultsPtr ) {
                if ( *interruptRequested_ ) {
                    LOG_INFO << "Match processor interrupted";
                    return tbb::flow::continue_msg{};
                }

                if ( !matchResultsPtr ) {
                    return tbb::flow::continue_msg{};
                }

                const auto& matchResults = *matchResultsPtr;

                if ( matchLimitReached.load( std::memory_order_relaxed ) ) {
                    LOG_DEBUG << "Discarding ordered chunk " << matchResults.sequence
                              << " after maximum match count was reached";
                    return tbb::flow::continue_msg{};
                }

                const auto matchProcessorStartTime = high_resolution_clock::now();

                if ( matchResults.processedLines.get() ) {

                    maxLength = qMax( maxLength, matchResults.maxLength );
                    auto acceptedMatches = matchResults.matchingLines;
                    if ( firstCountedLine > matchResults.chunkStart ) {
                        acceptedMatches.removeRangeClosed(
                            static_cast<uint64_t>( matchResults.chunkStart.get() ),
                            static_cast<uint64_t>( firstCountedLine.get() - 1 ) );
                    }
                    auto acceptedCount = acceptedMatches.cardinality();

                    if ( isCappedSearch ) {
                        const auto existingCount = static_cast<uint64_t>( nbMatches.get() );
                        const auto remaining = existingCount < *options_.maxMatches
                                                   ? *options_.maxMatches - existingCount
                                                   : 0u;
                        if ( acceptedCount > remaining ) {
                            LOG_DEBUG << "Truncating chunk " << matchResults.sequence << " from "
                                      << acceptedCount << " matches to remaining limit "
                                      << remaining;
                            SearchResultArray truncatedMatches;
                            for ( uint64_t index = 0; index < remaining; ++index ) {
                                uint64_t line = 0;
                                if ( acceptedMatches.select( index, &line ) ) {
                                    truncatedMatches.add( line );
                                }
                            }
                            acceptedMatches = std::move( truncatedMatches );
                            acceptedCount = acceptedMatches.cardinality();
                        }
                    }

                    const LinesCount matchesCount = LinesCount( acceptedCount );
                    nbMatches += matchesCount;

                    const auto processedLines = LinesCount{ matchResults.chunkStart.get()
                                                            + matchResults.processedLines.get() };

                    totalProcessedLines += matchResults.processedLines;

                    // After each block, copy the data to shared data
                    // and update the client
                    searchData.addAll( maxLength, acceptedMatches, matchesCount, processedLines );

                    LOG_DEBUG << "done Searching chunk starting at " << matchResults.chunkStart
                              << ", " << matchResults.processedLines << " lines read.";

                    if ( isCappedSearch
                         && static_cast<uint64_t>( nbMatches.get() ) >= *options_.maxMatches ) {
                        LOG_INFO << "Maximum match count reached at ordered chunk "
                                 << matchResults.sequence << ", accepted matches " << nbMatches;
                        searchData.markLimitReached();
                        matchLimitReached.store( true, std::memory_order_relaxed );
                    }
                }

                const auto matchProcessorEndTime = high_resolution_clock::now();
                matchCombiningDuration += duration_cast<microseconds>( matchProcessorEndTime
                                                                       - matchProcessorStartTime );
                const int percentage
                    = calculateProgress( totalProcessedLines.get(), totalLines.get() );

                if ( percentage > reportedPercentage || nbMatches > reportedMatches ) {

                    Q_EMIT searchProgressed( nbMatches, std::min( 99, percentage ), initialLine,
                                             searchGeneration_ );

                    reportedPercentage = percentage;
                    reportedMatches = nbMatches;
                }

                return tbb::flow::continue_msg{};
            } );

    tbb::flow::make_edge( blockPrefetcher, lineBlocksQueue );

    for ( auto& regexMatcher : regexMatchers ) {
        tbb::flow::make_edge( lineBlocksQueue, std::get<RegexMatcherNode>( regexMatcher ) );
        tbb::flow::make_edge( std::get<RegexMatcherNode>( regexMatcher ), resultsQueue );
    }

    if ( resultsSequencer ) {
        tbb::flow::make_edge( resultsQueue, *resultsSequencer );
        tbb::flow::make_edge( *resultsSequencer, matchProcessor );
    }
    else {
        tbb::flow::make_edge( resultsQueue, matchProcessor );
    }
    tbb::flow::make_edge( matchProcessor, blockPrefetcher.decrementer() );

    auto chunkStart = initialLine;
    uint64_t chunkSequence = 0;
    while ( chunkStart < endLine && !*interruptRequested_
            && !matchLimitReached.load( std::memory_order_relaxed ) ) {
        const auto lineSourceStartTime = high_resolution_clock::now();
        LOG_DEBUG << "Reading chunk starting at " << chunkStart;

        const auto linesInChunk
            = LinesCount( qMin( nbLinesInChunk.get(), ( endLine - chunkStart ).get() ) );
        auto lines = sourceLogData_.getLinesRaw( chunkStart, linesInChunk );

        /*LOG_DEBUG << "Sending chunk starting at " << chunkStart << ", " <<
            lines.second.size()
                << " lines read.";*/
        auto blockData = std::make_shared<SearchBlockData>(
            SearchBlockData{ chunkStart, std::move( lines ), chunkSequence++ } );

        const auto lineSourceEndTime = high_resolution_clock::now();
        const auto chunkReadTime
            = duration_cast<microseconds>( lineSourceEndTime - lineSourceStartTime );

        /*LOG_DEBUG << "Sent chunk starting at " << chunkStart << ", " <<
        blockData->lines.second.size()
                << " lines read in " << static_cast<float>( chunkReadTime.count() )
        / 1000.f
                << " ms";*/

        chunkStart = chunkStart + nbLinesInChunk;
        fileReadingDuration += chunkReadTime;

        while ( !blockPrefetcher.try_put( blockData ) && !*interruptRequested_
                && !matchLimitReached.load( std::memory_order_relaxed ) ) {
            std::this_thread::sleep_for( std::chrono::milliseconds( 1 ) );
        }
    }

    searchGraph.wait_for_all();

    high_resolution_clock::time_point t2 = high_resolution_clock::now();
    const auto durationUs = duration_cast<microseconds>( t2 - t1 );
    const auto durationMs = duration_cast<milliseconds>( t2 - t1 );

    LOG_INFO << "Searching done, overall duration " << durationUs;
    LOG_INFO << "Line reading took " << fileReadingDuration;
    LOG_INFO << "Results combining took " << matchCombiningDuration;

    for ( const auto& regexMatcher : regexMatchers ) {
        LOG_INFO << "Matching took " << std::get<microseconds>( regexMatcher );
    }

    const auto totalFileSize = sourceLogData_.getFileSize();

    const auto measuredLines = isCappedSearch ? totalProcessedLines : endLine - initialLine;
    const auto safeDurationMs = qMax<int64_t>( 1, durationMs.count() );
    LOG_INFO << "Searching perf "
             << static_cast<uint64_t>(
                    std::floor( 1000.f * static_cast<float>( measuredLines.get() )
                                / static_cast<float>( safeDurationMs ) ) )
             << " lines/s";
    LOG_INFO << "Searching io perf "
             << ( 1000.f * static_cast<float>( totalFileSize )
                  / static_cast<float>( safeDurationMs ) )
                    / ( 1024 * 1024 )
             << " MiB/s";

    LOG_DEBUG << "Search operation completed; terminal progress will be published after worker "
                 "finish dispatch";
    Q_EMIT searchFinished( searchGeneration_ );
}

// Called in the worker thread's context
void FullSearchOperation::run( SearchData& searchData )
{
    try {
        // Clear the shared data
        searchData.clear();
        doSearch( searchData, 0_lnum );
    } catch ( const std::exception& err ) {
        const auto errorString = QString( "FullSearchOperation failed: %1" ).arg( err.what() );
        reportSearchFailure( QStringLiteral( "Searching a file" ), errorString );
        searchData.clear();
    }
}

// Called in the worker thread's context
void UpdateSearchOperation::run( SearchData& searchData )
{
    try {
        auto initialLine = qMax( searchData.getLastProcessedLine(), initialPosition_ );

        if ( initialLine.get() >= 1 ) {
            // We need to re-search the last line because it might have
            // been updated (if it was not LF-terminated)
            --initialLine;
            // In case the last line matched, we don't want it to match twice.
            searchData.deleteMatch( initialLine );
        }

        doSearch( searchData, initialLine );
    } catch ( const std::exception& err ) {
        const auto errorString = QString( "UpdateSearchOpertaion failed: %1" ).arg( err.what() );
        reportSearchFailure( QStringLiteral( "Searching new lines of a file" ), errorString );
        searchData.clear();
    }
}
