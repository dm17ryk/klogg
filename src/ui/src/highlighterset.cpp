/*
 * Copyright (C) 2009, 2010, 2011 Nicolas Bonnefon and other contributors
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
 * Copyright (C) 2019 Anton Filimonov and other contributors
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

// This file implements classes Highlighter and HighlighterSet

#include <algorithm>
#include <iterator>
#include <qcolor.h>
#include <qnamespace.h>
#include <random>
#include <utility>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFuture>
#include <QFutureWatcher>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QtConcurrent>

#include <simdutf.h>

#include "containers.h"
#include "crc32.h"
#include "highlightersetedit.h"
#include "linetypes.h"
#include "log.h"
#include "regularexpression.h"
#include "regularexpressionpattern.h"
#include "uuid.h"

#include "highlighterset.h"

QRegularExpression::PatternOptions getPatternOptions( bool ignoreCase )
{
    QRegularExpression::PatternOptions options = QRegularExpression::UseUnicodePropertiesOption;

    if ( ignoreCase ) {
        options |= QRegularExpression::CaseInsensitiveOption;
    }
    return options;
}

Highlighter::Highlighter( const QString& pattern, bool ignoreCase, bool onlyMatch,
                          const QColor& foreColor, const QColor& backColor )
    : regexp_( pattern, getPatternOptions( ignoreCase ) )
    , highlightOnlyMatch_( onlyMatch )
    , color_{ foreColor, backColor }
{
    LOG_DEBUG << "New Highlighter, fore: " << color_.foreColor.name()
              << " back: " << color_.backColor.name();
}

QString Highlighter::pattern() const
{
    return regexp_.pattern();
}

void Highlighter::setPattern( const QString& pattern )
{
    regexp_.setPattern( pattern );
    optimizedRegexp_.reset();
}

bool Highlighter::ignoreCase() const
{
    return regexp_.patternOptions().testFlag( QRegularExpression::CaseInsensitiveOption );
}

void Highlighter::setIgnoreCase( bool ignoreCase )
{
    regexp_.setPatternOptions( getPatternOptions( ignoreCase ) );
    optimizedRegexp_.reset();
}

bool Highlighter::useRegex() const
{
    return useRegex_;
}

void Highlighter::setUseRegex( bool useRegex )
{
    useRegex_ = useRegex;
    optimizedRegexp_.reset();
}

bool Highlighter::highlightOnlyMatch() const
{
    return highlightOnlyMatch_;
}

void Highlighter::setHighlightOnlyMatch( bool onlyMatch )
{
    highlightOnlyMatch_ = onlyMatch;
}

bool Highlighter::variateColors() const
{
    return variateColors_;
}
void Highlighter::setVariateColors( bool variateColors )
{
    variateColors_ = variateColors;
}

int Highlighter::colorVariance() const
{
    return colorVariance_;
}

void Highlighter::setColorVariance( int colorVariance )
{
    colorVariance_ = std::clamp( colorVariance, 0, MaxColorVariance );
}

const QColor& Highlighter::foreColor() const
{
    return color_.foreColor;
}

void Highlighter::setForeColor( const QColor& foreColor )
{
    color_.foreColor = foreColor;
}

const QColor& Highlighter::backColor() const
{
    return color_.backColor;
}

void Highlighter::setBackColor( const QColor& backColor )
{
    color_.backColor = backColor;
}

std::pair<QColor, QColor> Highlighter::vairateColors( const QString& match ) const
{
    if ( !( variateColors_ && highlightOnlyMatch_ ) ) {
        return std::make_pair( color_.foreColor, color_.backColor );
    }

    std::uniform_int_distribution<int> colorDistribution( 100 - colorVariance_,
                                                          100 + colorVariance_ );

    std::minstd_rand0 generator( Crc32::calculate( match.toUtf8() ) );
    const auto factor = colorDistribution( generator );

    return std::make_pair( color_.foreColor.darker( factor ), color_.backColor.darker( factor ) );
}

RegularExpressionPattern Highlighter::expressionPattern() const
{
    RegularExpressionPattern result;
    result.pattern
        = useRegex_ ? regexp_.pattern() : QRegularExpression::escape( regexp_.pattern() );
    result.isCaseSensitive = !ignoreCase();
    result.isPrefilter = true;

    return result;
}

void Highlighter::compile() const
{
    if ( optimizedRegexp_ && optimizedRegexp_->isValid() ) {
        LOG_DEBUG << "Reusing compiled highlighter pattern";
        return;
    }

    const auto pattern
        = useRegex_ ? regexp_.pattern() : QRegularExpression::escape( regexp_.pattern() );

    optimizedRegexp_ = QRegularExpression( pattern, regexp_.patternOptions() );
    if ( !optimizedRegexp_->isValid() ) {
        LOG_WARNING << "Skipping invalid highlighter pattern " << pattern << ": "
                    << optimizedRegexp_->errorString();
        return;
    }
    optimizedRegexp_->optimize();
}

bool Highlighter::matchLine( const QString& line, klogg::vector<HighlightedMatch>& matches ) const
{
    matches.clear();

    if ( !optimizedRegexp_ ) {
        compile();
    }
    if ( !optimizedRegexp_ || !optimizedRegexp_->isValid() ) {
        return false;
    }

    QRegularExpressionMatchIterator matchIterator = optimizedRegexp_->globalMatch( line );

    while ( matchIterator.hasNext() ) {
        QRegularExpressionMatch match = matchIterator.next();
        if ( optimizedRegexp_->captureCount() > 0 ) {
            matches.reserve( static_cast<size_t>( match.lastCapturedIndex() ) );
            for ( int i = 1; i <= match.lastCapturedIndex(); ++i ) {

                const auto colors = vairateColors( match.captured( i ) );

                matches.emplace_back( LineColumn{ match.capturedStart( i ) },
                                      LineLength{ match.capturedLength( i ) }, colors.first,
                                      colors.second );
            }
        }
        else {
            const auto colors = vairateColors( match.captured( 0 ) );

            matches.emplace_back( LineColumn{ match.capturedStart( 0 ) },
                                  LineLength{ match.capturedLength( 0 ) }, colors.first,
                                  colors.second );
        }
    }

    return ( !matches.empty() );
}

HighlighterSet HighlighterSet::createNewSet( const QString& name )
{
    return HighlighterSet{ name };
}

HighlighterSet::HighlighterSet( const QString& name )
    : name_( name )
    , id_( generateIdFromUuid() )
{
}

QString HighlighterSet::name() const
{
    return name_;
}

QString HighlighterSet::id() const
{
    return id_;
}

const QList<Highlighter>& HighlighterSet::highlighters() const
{
    return highlighterList_;
}

QList<Highlighter>& HighlighterSet::highlighters()
{
    return highlighterList_;
}

bool HighlighterSet::isEmpty() const
{
    return highlighterList_.isEmpty();
}

QString HighlighterSet::patternSignature() const
{
    QString signature;
    for ( const auto& highlighter : highlighterList_ ) {
        signature += highlighter.pattern();
        signature += QLatin1Char( '\0' );
        signature += highlighter.ignoreCase() ? QLatin1Char( '1' ) : QLatin1Char( '0' );
        signature += highlighter.useRegex() ? QLatin1Char( '1' ) : QLatin1Char( '0' );
        signature += highlighter.highlightOnlyMatch() ? QLatin1Char( '1' ) : QLatin1Char( '0' );
        signature += QLatin1Char( '\0' );
    }
    return signature;
}

klogg::vector<RegularExpressionPattern>
HighlighterSet::validPatterns( QVector<int>& highlighterIndexes ) const
{
    highlighterIndexes.clear();
    klogg::vector<RegularExpressionPattern> patterns;
    patterns.reserve( static_cast<size_t>( highlighterList_.size() ) );

    for ( int index = 0; index < highlighterList_.size(); ++index ) {
        const auto pattern = highlighterList_.at( index ).expressionPattern();
        const auto regex = static_cast<QRegularExpression>( pattern );
        if ( !regex.isValid() ) {
            LOG_WARNING << "Skipping invalid highlighter pattern " << pattern.pattern << ": "
                        << regex.errorString();
            continue;
        }

        patterns.emplace_back( pattern );
        highlighterIndexes.append( index );
    }
    return patterns;
}

void HighlighterSet::compile() const
{
    auto signature = patternSignature();
    if ( compiledExpression_ && compiledPatternSignature_ == signature ) {
        LOG_DEBUG << "Reusing compiled highlighter set " << name_;
        return;
    }
    // A finished background compilation of the same patterns: take it rather than compiling.
    if ( pendingCompilation_ && pendingCompilation_->signature == signature
         && takeFinishedCompilation() && compiledExpression_ ) {
        return;
    }

    pendingCompilation_.reset();
    QVector<int> highlighterIndexes;
    const auto patterns = validPatterns( highlighterIndexes );
    compiledExpression_ = std::make_shared<MultiRegularExpression>( patterns );
    compiledPatternToHighlighterIndex_ = std::move( highlighterIndexes );
    compiledPatternSignature_ = std::move( signature );
}

void HighlighterSet::compileInBackground() const
{
    auto signature = patternSignature();
    if ( ( compiledExpression_ && compiledPatternSignature_ == signature )
         || ( pendingCompilation_ && pendingCompilation_->signature == signature ) ) {
        return;
    }

    invalidateCompiled();
    auto job = std::make_shared<HighlighterCompileJob>();
    job->signature = std::move( signature );
    auto patterns = validPatterns( job->patternToHighlighterIndex );
    if ( patterns.empty() ) {
        // Nothing to compile on a worker (and nothing for the accelerated engine to accept).
        compile();
        return;
    }

    LOG_INFO << "Compiling highlighter set " << name_ << " in the background, patterns="
             << patterns.size();
    pendingCompilation_ = job;
    HighlighterCompilation::instance().request( std::move( job ), std::move( patterns ) );
}

bool HighlighterSet::isCompilePending() const
{
    return pendingCompilation_ != nullptr && !pendingCompilation_->finished;
}

void HighlighterSet::waitForCompilation() const
{
    // The result is delivered on this thread's event loop. Bounded: a test fails, never hangs.
    QElapsedTimer timer;
    timer.start();
    while ( isCompilePending() && timer.elapsed() < 60000 ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents );
        QThread::msleep( 5 );
    }
    takeFinishedCompilation();
}

bool HighlighterSet::takeFinishedCompilation() const
{
    if ( !pendingCompilation_ || !pendingCompilation_->finished ) {
        return false;
    }

    // Copies of the set share the job: each takes the result for itself.
    const auto job = std::move( pendingCompilation_ );
    if ( !job->expression ) {
        // Superseded before it started, or failed: compile here instead.
        compile();
        return true;
    }
    compiledExpression_ = job->expression;
    compiledPatternToHighlighterIndex_ = job->patternToHighlighterIndex;
    compiledPatternSignature_ = job->signature;
    return true;
}

void HighlighterSet::invalidateCompiled() const
{
    compiledExpression_.reset();
    compiledPatternToHighlighterIndex_.clear();
    compiledPatternSignature_.clear();
    pendingCompilation_.reset();
}

HighlighterCompilation& HighlighterCompilation::instance()
{
    static HighlighterCompilation* const compilation = [] {
        auto* notifier = new HighlighterCompilation();
        // Its watcher and signal belong to the GUI thread, whichever thread asks first.
        if ( auto* application = QCoreApplication::instance() ) {
            notifier->moveToThread( application->thread() );
            notifier->setParent( application );
        }
        return notifier;
    }();
    return *compilation;
}

void HighlighterCompilation::request( std::shared_ptr<HighlighterCompileJob> job,
                                      klogg::vector<RegularExpressionPattern> patterns )
{
    if ( running_ ) {
        // One compilation runs at a time; of the requests made meanwhile only the newest starts
        // (#246: quick set toggles must not queue one multi-second compilation each).
        if ( next_ ) {
            next_->finished = true; // superseded: never compiled, its owner compiles on demand
        }
        next_ = std::move( job );
        nextPatterns_ = std::move( patterns );
        return;
    }
    start( std::move( job ), std::move( patterns ) );
}

void HighlighterCompilation::start( std::shared_ptr<HighlighterCompileJob> job,
                                    klogg::vector<RegularExpressionPattern> patterns )
{
    running_ = true;
    // The worker touches no QObject: the watcher, a child of this object on the GUI thread,
    // reports the end (at exit it is destroyed with this object while the worker may run on).
    auto future = QtConcurrent::run( [ compiledPatterns = std::move( patterns ) ]() {
        return std::make_shared<MultiRegularExpression>( compiledPatterns );
    } );
    auto* watcher = new QFutureWatcher<std::shared_ptr<MultiRegularExpression>>( this );
    connect( watcher, &QFutureWatcherBase::finished, this, [ this, watcher, job ]() {
        try {
            job->expression = watcher->result();
        } catch ( const std::exception& error ) {
            // Never let a worker's failure reach painting: the owner compiles on demand.
            LOG_ERROR << "Background highlighter compilation failed: " << error.what();
        }
        job->finished = true;
        watcher->deleteLater();
        running_ = false;
        if ( next_ ) {
            auto next = std::move( next_ );
            start( std::move( next ), std::move( nextPatterns_ ) );
        }
        Q_EMIT finished();
    } );
    watcher->setFuture( future );
}

HighlighterMatchType HighlighterSet::matchLine( const QString& line,
                                                HighlightedMatchRanges& matches ) const
{
    if ( highlighterList_.empty() ) {
        return HighlighterMatchType::NoMatch;
    }

    if ( !compiledExpression_ ) {
        if ( pendingCompilation_ ) {
            // Still compiling in the background (#246): no highlighting yet, never a wait here.
            if ( !takeFinishedCompilation() ) {
                return HighlighterMatchType::NoMatch;
            }
        }
        else {
            compile();
        }
    }

    klogg::vector<char> utf8Data( static_cast<size_t>( line.size() * 4 ) );
    const auto resultSize
        = simdutf::convert_utf16_to_utf8( reinterpret_cast<const char16_t*>( line.utf16() ),
                                          static_cast<size_t>( line.size() ), utf8Data.data() );

    auto matcher = compiledExpression_->createMatcher();
    klogg::vector<std::pair<RegularExpressionPattern, bool>> matchedPatterns
        = matcher->match( std::string_view{ utf8Data.data(), resultSize } );

    QVector<bool> matchedByHighlighter( highlighterList_.size(), false );
    const auto matchedPatternCount = static_cast<int>( matchedPatterns.size() );
    const auto mappedPatternCount
        = static_cast<int>( compiledPatternToHighlighterIndex_.size() );
    const auto matchedCount = qMin( matchedPatternCount, mappedPatternCount );
    for ( int patternIndex = 0; patternIndex < matchedCount; ++patternIndex ) {
        if ( matchedPatterns[ static_cast<size_t>( patternIndex ) ].second ) {
            const auto highlighterIndex
                = compiledPatternToHighlighterIndex_.at( patternIndex );
            if ( highlighterIndex >= 0 && highlighterIndex < matchedByHighlighter.size() ) {
                matchedByHighlighter[ highlighterIndex ] = true;
            }
        }
    }

    auto matchType = HighlighterMatchType::NoMatch;

    for ( int index = static_cast<int>( highlighterList_.size() ) - 1; index >= 0; --index ) {
        const Highlighter& hl = highlighterList_[ index ];
        if ( !matchedByHighlighter[ index ] ) {
            continue;
        }

        klogg::vector<HighlightedMatch> thisMatches;
        if ( !hl.matchLine( line, thisMatches ) ) {
            continue;
        }

        if (hl.highlightOnlyMatch()) {
            if ( matchType != HighlighterMatchType::LineMatch ) {
                matchType = HighlighterMatchType::WordMatch;
            }
            matches.addMatches( thisMatches );
        }
        else {
            matchType = HighlighterMatchType::LineMatch;
            matches.clear();
            matches.addMatch(
                { 0_lcol, LineLength{ line.size() }, hl.foreColor(), hl.backColor() } );
        }
    }

    return matchType;
}

//
// Persistable virtual functions implementation
//

void Highlighter::saveToStorage( QSettings& settings ) const
{
    LOG_DEBUG << "Highlighter::saveToStorage";

    settings.setValue( "regexp", regexp_.pattern() );
    settings.setValue( "ignore_case", regexp_.patternOptions().testFlag(
                                          QRegularExpression::CaseInsensitiveOption ) );
    settings.setValue( "match_only", highlightOnlyMatch_ );
    settings.setValue( "use_regex", useRegex_ );
    settings.setValue( "variate_colors", variateColors_ );
    settings.setValue( "color_variance", colorVariance_ );
    // save colors as user friendly strings in config
    settings.setValue( "fore_colour", color_.foreColor.name( QColor::HexArgb ) );
    settings.setValue( "back_colour", color_.backColor.name( QColor::HexArgb ) );
}

void Highlighter::retrieveFromStorage( QSettings& settings )
{
    LOG_DEBUG << "Highlighter::retrieveFromStorage";

    optimizedRegexp_.reset();

    regexp_ = QRegularExpression(
        settings.value( "regexp" ).toString(),
        getPatternOptions( settings.value( "ignore_case", false ).toBool() ) );
    highlightOnlyMatch_ = settings.value( "match_only", false ).toBool();
    useRegex_ = settings.value( "use_regex", true ).toBool();
    variateColors_ = settings.value( "variate_colors", false ).toBool();
    setColorVariance( settings.value( "color_variance", 15 ).toInt() );
    color_.foreColor = QColor( settings.value( "fore_colour" ).toString() );
    color_.backColor = QColor( settings.value( "back_colour" ).toString() );
}

void HighlighterSet::saveToStorage( QSettings& settings ) const
{
    LOG_DEBUG << "HighlighterSet::saveToStorage";

    settings.beginGroup( "HighlighterSet" );
    settings.setValue( "version", HighlighterSet_VERSION );
    settings.setValue( "name", name_ );
    settings.setValue( "id", id_ );
    settings.remove( "highlighters" );
    settings.beginWriteArray( "highlighters" );
    for ( int i = 0; i < highlighterList_.size(); ++i ) {
        settings.setArrayIndex( i );
        highlighterList_[ i ].saveToStorage( settings );
    }
    settings.endArray();
    settings.endGroup();
}

void HighlighterSet::retrieveFromStorage( QSettings& settings )
{
    LOG_DEBUG << "HighlighterSet::retrieveFromStorage";

    highlighterList_.clear();

    if ( settings.contains( "FilterSet/version" ) ) {
        LOG_INFO << "HighlighterSet found old filters";
        settings.beginGroup( "FilterSet" );
        if ( settings.value( "version" ).toInt() <= FilterSet_VERSION ) {
            name_ = settings.value( "name", "Highlighters set" ).toString();
            id_ = settings.value( "id", generateIdFromUuid() ).toString();
            int size = settings.beginReadArray( "filters" );
            for ( int i = 0; i < size; ++i ) {
                settings.setArrayIndex( i );
                Highlighter highlighter;
                highlighter.retrieveFromStorage( settings );
                highlighterList_.append( std::move( highlighter ) );
            }
            settings.endArray();
        }
        else {
            LOG_ERROR << "Unknown version of filterSet, ignoring it...";
        }
        settings.endGroup();
        settings.remove( "FilterSet" );

        saveToStorage( settings );
        settings.sync();
    }
    else if ( settings.contains( "HighlighterSet/version" ) ) {
        settings.beginGroup( "HighlighterSet" );
        if ( settings.value( "version" ).toInt() <= HighlighterSet_VERSION ) {
            name_ = settings.value( "name", "Highlighters set" ).toString();
            id_ = settings.value( "id", generateIdFromUuid() ).toString();
            int size = settings.beginReadArray( "highlighters" );
            for ( int i = 0; i < size; ++i ) {
                settings.setArrayIndex( i );
                Highlighter highlighter;
                highlighter.retrieveFromStorage( settings );
                highlighterList_.append( std::move( highlighter ) );
            }
            settings.endArray();
        }
        else {
            LOG_ERROR << "Unknown version of highlighterSet, ignoring it...";
        }
        settings.endGroup();
    }
}

const QList<HighlighterSet>& HighlighterSetCollection::highlighterSets() const
{
    return highlighters_;
}

QList<HighlighterSet>& HighlighterSetCollection::highlighterSets()
{
    return highlighters_;
}

void HighlighterSetCollection::setHighlighterSets( const QList<HighlighterSet>& highlighters )
{
    highlighters_ = highlighters;

    // An enabled pack's set stays active too (E16c2): which sets are active is the user's state.
    const auto listed = listedSets();
    activeSets_.erase( std::remove_if( activeSets_.begin(), activeSets_.end(),
                                       [ &listed ]( const auto& setId ) {
                                           return std::none_of(
                                               listed.cbegin(), listed.cend(),
                                               [ &setId ]( const ListedHighlighterSet& item ) {
                                                   return item.set.id() == setId;
                                               } );
                                       } ),
                       activeSets_.end() );
    updateCombinedSet();
}

const HighlighterSet& HighlighterSetCollection::currentActiveSet() const
{
    return combinedActiveSet_;
}

PackHighlighters& PackHighlighters::instance()
{
    static PackHighlighters highlighters;
    return highlighters;
}

void PackHighlighters::setSets( const QList<ListedHighlighterSet>& sets )
{
    sets_ = sets;
    LOG_INFO << "Pack highlighter sets applied sets=" << sets_.size();
    // The active pack sets highlight with their new rules at once. The registry applies the packs
    // before CILogg first reads the user's highlighters (KloggApp attaches it before main syncs
    // them); that first read combines the pack sets itself.
    if ( HighlighterSetCollection::isInitialized() ) {
        HighlighterSetCollection::get().refreshPackSets();
    }
    Q_EMIT changed();
}

QList<ListedHighlighterSet> HighlighterSetCollection::listedSets() const
{
    QList<ListedHighlighterSet> sets;
    QSet<QString> ids;
    for ( const auto& set : highlighters_ ) {
        sets.append( { set, QString{}, QString{} } );
        ids.insert( set.id() );
    }
    QList<ListedHighlighterSet> packs;
    for ( const auto& listed : PackHighlighters::instance().sets() ) {
        if ( !ids.contains( listed.set.id() ) ) {
            packs.append( listed );
        }
    }
    // The user's sets grew past the limit after the packs were enabled (enabling is checked):
    // the packs' sets give way, never the user's.
    if ( sets.size() + packs.size() > MaxListedHighlighterSets ) {
        LOG_WARNING << "Pack highlighter sets not listed: own=" << sets.size()
                    << " packs=" << packs.size() << " limit=" << MaxListedHighlighterSets;
        return sets;
    }
    sets.append( packs );
    return sets;
}

void HighlighterSetCollection::refreshPackSets()
{
    updateCombinedSet();
}

void HighlighterSetCollection::updateCombinedSet()
{
    combinedActiveSet_.highlighterList_.clear();

    // The user's sets and the enabled packs' (E16c2), in list order.
    for ( const auto& listed : listedSets() ) {
        if ( !activeSets_.contains( listed.set.id() ) ) {
            continue;
        }
        combinedActiveSet_.highlighterList_.append( listed.set.highlighterList_ );
    }

    // Compiling a large combined set can take seconds (#246): the application's collection,
    // whose set the views paint with, compiles it in the background (the first paint after
    // startup or after a pack change used to compile it on the GUI thread). Other instances
    // (exports, dialogs) never match lines; they compile only if ever asked to.
    if ( isInitialized() && this == &HighlighterSetCollection::get() ) {
        combinedActiveSet_.compileInBackground();
    }
    else {
        combinedActiveSet_.invalidateCompiled();
    }
}

QStringList HighlighterSetCollection::activeSetIds() const
{
    return activeSets_;
}

void HighlighterSetCollection::activateSet( const QString& setId )
{
    LOG_INFO << "activating set " << setId;
    // The user's sets and the enabled packs' (E16c2) can be activated.
    const auto listed = listedSets();
    const bool known = std::any_of( listed.cbegin(), listed.cend(), [ &setId ]( const auto& item ) {
        return item.set.id() == setId;
    } );
    if ( !known || activeSets_.contains( setId ) ) {
        LOG_WARNING << "Set not found or already active";
        return;
    }

    activeSets_.append( setId );
    updateCombinedSet();
}

void HighlighterSetCollection::deactivateSet( const QString& setId )
{
    LOG_INFO << "deactivating set " << setId;
    activeSets_.removeAll( setId );
    updateCombinedSet();
}

void HighlighterSetCollection::deactivateAll()
{
    LOG_INFO << "deactivating all sets";
    activeSets_.clear();
    updateCombinedSet();
}

bool HighlighterSetCollection::hasSet( const QString& setId ) const
{
    return std::any_of( highlighters_.begin(), highlighters_.end(),
                        [ setId ]( const auto& s ) { return s.id() == setId; } );
}

bool HighlighterSetCollection::hasSetByName( const QString& setName ) const
{
    return std::any_of( highlighters_.begin(), highlighters_.end(),
                        [ setName ]( const auto& s ) { return s.name() == setName; } );
}

QList<QuickHighlighter> HighlighterSetCollection::quickHighlighters() const
{
    return quickHighlighters_;
}

void HighlighterSetCollection::setQuickHighlighters(
    const QList<QuickHighlighter>& quickHighlighters )
{
    quickHighlighters_ = quickHighlighters;
}

void HighlighterSetCollection::saveToStorage( QSettings& settings ) const
{
    LOG_INFO << "HighlighterSetCollection::saveToStorage, v" << HighlighterSetCollection_VERSION;

    settings.beginGroup( "HighlighterSetCollection" );
    settings.setValue( "version", HighlighterSetCollection_VERSION );
    settings.setValue( "active_sets", activeSets_ );

    LOG_INFO << activeSets_;

    settings.remove( "sets" );
    settings.beginWriteArray( "sets" );
    for ( int i = 0; i < highlighters_.size(); ++i ) {
        settings.setArrayIndex( i );
        highlighters_[ i ].saveToStorage( settings );
    }
    settings.endArray();
    settings.remove( "quick" );
    settings.beginWriteArray( "quick" );
    for ( int i = 0; i < quickHighlighters_.size(); ++i ) {
        settings.setArrayIndex( i );
        settings.setValue( "name", quickHighlighters_[ i ].name );
        settings.setValue( "fore_colour",
                           quickHighlighters_[ i ].color.foreColor.name( QColor::HexArgb ) );
        settings.setValue( "back_colour",
                           quickHighlighters_[ i ].color.backColor.name( QColor::HexArgb ) );
        settings.setValue( "cycle", quickHighlighters_[ i ].useInCycle );
    }
    settings.endArray();
    settings.endGroup();
}

void HighlighterSetCollection::retrieveFromStorage( QSettings& settings )
{
    LOG_DEBUG << "HighlighterSetCollection::retrieveFromStorage";

    highlighters_.clear();
    quickHighlighters_.clear();

    if ( settings.contains( "HighlighterSetCollection/version" ) ) {
        settings.beginGroup( "HighlighterSetCollection" );
        if ( settings.value( "version" ).toInt() <= HighlighterSetCollection_VERSION ) {
            int size = settings.beginReadArray( "sets" );
            for ( int i = 0; i < size; ++i ) {
                settings.setArrayIndex( i );
                HighlighterSet highlighterSet;
                highlighterSet.retrieveFromStorage( settings );
                highlighters_.append( std::move( highlighterSet ) );
            }
            settings.endArray();

            activeSets_ = settings.value( "active_sets" ).toStringList();

            auto currentSet = settings.value( "current" ).toString();
            settings.remove( "current" );
            if ( !currentSet.isEmpty() ) {
                activateSet( currentSet );
                settings.setValue( "active_sets", activeSets_ );
            }

            size = settings.beginReadArray( "quick" );
            for ( int i = 0; i < size; ++i ) {
                settings.setArrayIndex( i );
                QuickHighlighter quickHighlighter;
                quickHighlighter.color.foreColor
                    = QColor( settings.value( "fore_colour" ).toString() );
                quickHighlighter.color.backColor
                    = QColor( settings.value( "back_colour" ).toString() );
                quickHighlighter.useInCycle = settings.value( "cycle", true ).toBool();

                quickHighlighter.name
                    = settings.value( "name", QString( "Color label %1" ).arg( i + 1 ) ).toString();

                quickHighlighters_.append( std::move( quickHighlighter ) );
            }
            settings.endArray();
        }
        else {
            LOG_ERROR << "Unknown version of HighlighterSetCollection, ignoring it...";
        }

        settings.endGroup();
    }

    QList<QuickHighlighter> defaultLabels;
    defaultLabels.append( { QApplication::tr( "Color label 1" ),
                            { QColor{ "#001e80" }, QColor{ "#a1b7ff" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 2" ),
                            { QColor{ "#80005D" }, QColor{ "#ffa1c6" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 3" ),
                            { QColor{ "#0f8000" }, QColor{ "#acffa1" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 4" ),
                            { QColor{ "#806000" }, QColor{ "#ffe8a1" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 5" ),
                            { QColor{ "#420080" }, QColor{ "#d2a1ff" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 6" ),
                            { QColor{ "#007f80" }, QColor{ "#a1feff" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 7" ),
                            { QColor{ "#004e80" }, QColor{ "#a1dbff" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 8" ),
                            { QColor{ "#120080" }, QColor{ "#a29ccf" } },
                            true } );
    defaultLabels.append( { QApplication::tr( "Color label 9" ), { QColor{}, Qt::gray }, true } );

    if ( quickHighlighters_.size() < defaultLabels.size() ) {
        LOG_WARNING << "Got " << quickHighlighters_.size() << " quick highlighters";
        std::copy( defaultLabels.begin() + quickHighlighters_.size(), defaultLabels.end(),
                   std::back_inserter( quickHighlighters_ ) );
    }
    else if ( quickHighlighters_.size() > defaultLabels.size() ) {
        LOG_WARNING << "Got " << quickHighlighters_.size() << " quick highlighters";

        quickHighlighters_.erase( quickHighlighters_.begin() + defaultLabels.size(),
                                  quickHighlighters_.end() );
    }

    HighlighterSet oldHighlighterSet;
    oldHighlighterSet.retrieveFromStorage( settings );
    if ( !oldHighlighterSet.isEmpty() ) {
        LOG_INFO << "Importing old HighlighterSet";
        activateSet( oldHighlighterSet.id() );
        highlighters_.append( std::move( oldHighlighterSet ) );
        settings.remove( "HighlighterSet" );
        saveToStorage( settings );
    }

    LOG_INFO << "Loaded " << highlighters_.size() << " highlighter sets";
    updateCombinedSet();
}
