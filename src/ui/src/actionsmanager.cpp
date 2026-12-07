#include "actionsmanager.h"

#include <QHash>
#include <QSet>
#include <QSettings>
#include <algorithm>
#include <utility>

#include "actionsconfigparser.h"
#include "log.h"
#include "persistentinfo.h"
#include "startupprogress.h"

namespace {
// The next id of the user's: after the highest, or the lowest free one once that would reach the
// ids kept for configuration packs (PackItemIdBase when there is none).
template <typename Definition>
int nextDefinitionId( const QVector<Definition>& definitions )
{
    int maxId = 0;
    QSet<int> used;
    for ( const auto& definition : definitions ) {
        maxId = qMax( maxId, definition.id );
        used.insert( definition.id );
    }
    if ( maxId + 1 < PackItemIdBase ) {
        return maxId + 1;
    }
    for ( int id = 1; id < PackItemIdBase; ++id ) {
        if ( !used.contains( id ) ) {
            return id;
        }
    }
    return PackItemIdBase;
}

// The run-time id of a step whose pack action no enabled pack has: it runs nothing.
constexpr int UnresolvedPackAction = -2;

void setError( QString* errorMessage, const QString& message )
{
    if ( errorMessage != nullptr ) {
        *errorMessage = message;
    }
}

// The settings key of a pack item's run-time id ("actions", "responses") or on/off state ("on").
QString packKey( const QString& packId, const char* what, int localId )
{
    return QStringLiteral( "PackActions/%1/%2/%3" )
        .arg( packId, QLatin1String( what ) )
        .arg( localId );
}

// A pack item's run-time id: the one kept in the settings, else the next free one, kept from now
// on, so a scenario or a response of the user's that names it finds it after a restart, an update
// or a disable and enable. Never one in `taken` (the user's ids of that kind, as an older CILogg
// let them reach the range, and the ids given in this pass): such a kept id is given again.
int packItemId( QSettings& settings, const QString& packId, bool response, int localId,
                QSet<int>* taken )
{
    const auto key = packKey( packId, response ? "responses" : "actions", localId );
    bool ok = false;
    const auto kept = settings.value( key ).toInt( &ok );
    if ( ok && kept >= PackItemIdBase && !taken->contains( kept ) ) {
        taken->insert( kept );
        return kept;
    }
    auto next
        = qMax( settings.value( QStringLiteral( "PackActions/nextId" ) ).toInt(), PackItemIdBase );
    while ( taken->contains( next ) ) {
        ++next;
    }
    settings.setValue( key, next );
    settings.setValue( QStringLiteral( "PackActions/nextId" ), next + 1 );
    taken->insert( next );
    return next;
}

// Where the approval of a response's programs is kept (#259b).
QString processApprovalKey( int responseId )
{
    return QStringLiteral( "Actions/processApprovals/%1" ).arg( responseId );
}

QString packProcessApprovalKey( const QString& packId, int localId )
{
    return QStringLiteral( "Actions/processApprovals/pack/%1/%2" ).arg( packId ).arg( localId );
}

bool approvalHolds( const QString& key, const ResponseDefinition& response )
{
    const auto fingerprint = responseProcessFingerprint( response );
    return fingerprint.isEmpty()
           || PersistentInfo::getSettings( app_settings{} ).value( key ).toString() == fingerprint;
}

// "<pack-id>/<local-id>" -> its parts; nothing when it is not one.
std::optional<std::pair<QString, int>> splitNamespacedId( const QString& text )
{
    const auto slash = text.lastIndexOf( '/' );
    if ( slash <= 0 ) {
        return std::nullopt;
    }
    bool ok = false;
    const auto local = text.mid( slash + 1 ).toInt( &ok );
    if ( !ok || local < 0 || QString::number( local ) != text.mid( slash + 1 ) ) {
        return std::nullopt;
    }
    return std::pair{ text.left( slash ), local };
}

// The listed items of a kind: none while the user's and the packs' would pass the limit, or while
// the actions they run give way (`dependsOn` past the limit).
template <typename Listed, typename Own>
QVector<Listed> listedPackItems( const QVector<Own>& own, const QVector<Listed>& packs,
                                 bool dependsOnGivesWay = false )
{
    return dependsOnGivesWay || own.size() + packs.size() > MaxListedActionItems ? QVector<Listed>{}
                                                                                 : packs;
}
} // namespace

QString namespacedItemId( const QString& packId, int localId )
{
    return packId + QLatin1Char( '/' ) + QString::number( localId );
}

bool ActionsManager::validateResponseLinks( const ResponseDefinition& response,
                                            QString* errorMessage ) const
{
    // The user's actions and the listed packs' (a response of the user's may run a pack action).
    // A step that names a pack action no enabled pack has stays as it is (it runs nothing until
    // that pack is enabled, as after an import), so the response can still be edited.
    // An inline step sends its own sequence, and a process step starts a program, so they link to
    // nothing (#259).
    bool hasActionStep = false;
    for ( const auto& step : response.response.steps ) {
        if ( !step.runsAction() ) {
            continue;
        }
        hasActionStep = true;
        if ( !step.packAction.isEmpty() && step.actionId == UnresolvedPackAction ) {
            continue;
        }
        if ( findActionById( step.actionId ) == nullptr ) {
            setError( errorMessage,
                      QObject::tr( "Response linked action id %1 was not found." ).arg( step.actionId ) );
            return false;
        }
    }

    if ( response.response.hasActionId && response.response.actionId >= 0 && !hasActionStep
         && findActionById( response.response.actionId ) == nullptr ) {
        setError( errorMessage,
                  QObject::tr( "Response linked action id %1 was not found." )
                      .arg( response.response.actionId ) );
        return false;
    }

    return true;
}

bool ActionsManager::packActionsGiveWay() const
{
    return actions_.size() + packActions_.size() > MaxListedActionItems;
}

quint64 ActionsManager::packGeneration() const
{
    return packGeneration_;
}

void ActionsManager::forgetPack( const QString& packId )
{
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( QStringLiteral( "PackActions/%1/on" ).arg( packId ) );
    LOG_INFO << "Pack response states forgotten pack=" << packId.toStdString();
}

QStringList ActionsManager::linkPackSteps( ResponseDefinition* response ) const
{
    QStringList missing;
    auto& run = response->response;
    for ( auto& step : run.steps ) {
        if ( !step.runsAction() ) {
            continue;
        }
        if ( !step.packAction.isEmpty() ) {
            const auto id = resolvePackAction( step.packAction );
            step.actionId = id.value_or( UnresolvedPackAction );
            if ( !id ) {
                missing.append( step.packAction );
            }
        }
        else if ( const auto* listed = packAction( step.actionId ) ) {
            step.packAction = namespacedItemId( listed->packId, listed->localId );
        }
    }
    if ( std::any_of( run.steps.cbegin(), run.steps.cend(),
                      []( const ResponseActionStep& step ) { return step.runsAction(); } ) ) {
        syncResponseActionId( &run );
    }
    return missing;
}

QString ActionsManager::packItemRefusal( int id, bool response ) const
{
    if ( response ) {
        const auto* listed = packResponse( id );
        return listed && findResponseById( id ) == &listed->response
                   ? tr( "Response %1 belongs to the pack \"%2\" (%3): copy it to change it as "
                         "yours, or edit the pack's item." )
                         .arg( id )
                         .arg( listed->packName,
                               namespacedItemId( listed->packId, listed->localId ) )
                   : QString{};
    }
    const auto* listed = packAction( id );
    return listed && findActionById( id ) == &listed->action
               ? tr( "Action %1 belongs to the pack \"%2\" (%3): copy it to change it as yours, "
                     "or edit the pack's item." )
                     .arg( id )
                     .arg( listed->packName, namespacedItemId( listed->packId, listed->localId ) )
               : QString{};
}

ActionsManager& ActionsManager::instance()
{
    static ActionsManager manager;
    return manager;
}

void ActionsManager::loadFromRepository()
{
    StartupProgress::advance( QObject::tr( "Loading actions repository" ) );
    const auto result = repository_.load();
    if ( !result.errors.isEmpty() ) {
        LOG_WARNING << "Failed to load actions: " << result.errors.join( "; " ).toStdString();
    }
    // #259b review round 6: what the file held that CILogg could not take as written (a process
    // step kept but refused, an unknown field kept as it is, ...) is logged, one line each.
    for ( const auto& warning : result.warnings ) {
        LOG_WARNING << "Actions file: " << warning.toStdString();
    }
    actions_ = result.actions;
    responses_ = result.responses;
    reportedUnapproved_.clear();
    normalizeActionDefinitions( &actions_ );
    normalizeResponseDefinitions( &responses_ );
    // Approvals of responses no longer in the set (edited away outside CILogg, say) go with them,
    // but only after a load that read the file (#259b review round 4): a file CILogg cannot read
    // loads as no responses at all, and would otherwise take every approval with it.
    if ( result.errors.isEmpty() ) {
        forgetApprovalsOfRemovedResponses();
    }
    else {
        LOG_WARNING << "Response process approvals kept: the actions file did not load";
    }
    // An older CILogg let the user's ids reach the packs' range: the packs' never take them.
    applyPackItems();
    for ( const auto& action : actions_ ) {
        StartupProgress::advance( QObject::tr( "Loading action" ), action.name );
    }
    for ( const auto& response : responses_ ) {
        StartupProgress::advance( QObject::tr( "Loading response" ), response.name );
    }
    autoResponsesEnabled_
        = PersistentInfo::getSettings( app_settings{} )
              .value( "Actions/autoResponsesEnabled", true )
              .toBool();
    Q_EMIT actionsChanged();
    Q_EMIT responsesChanged();
    Q_EMIT autoResponsesEnabledChanged( autoResponsesEnabled_ );
}

ActionsImportResult ActionsManager::importFromDefinitions(
    QVector<ActionDefinition> actions,
    QVector<ResponseDefinition> responses )
{
    ActionsImportResult result;
    // Ids from PackItemIdBase on are the configuration packs' (links to them stay: a response of
    // the user's may run a pack action).
    for ( const auto& action : actions ) {
        if ( action.id >= PackItemIdBase ) {
            result.errors.push_back( tr( "Action id %1 is kept for configuration packs (ids from "
                                         "%2 on)." )
                                         .arg( action.id )
                                         .arg( PackItemIdBase ) );
        }
    }
    for ( const auto& response : responses ) {
        if ( response.id >= PackItemIdBase ) {
            result.errors.push_back( tr( "Response id %1 is kept for configuration packs (ids "
                                         "from %2 on)." )
                                         .arg( response.id )
                                         .arg( PackItemIdBase ) );
        }
    }
    if ( !result.errors.isEmpty() ) {
        return result;
    }
    normalizeActionDefinitions( &actions );
    normalizeResponseDefinitions( &responses );
    // A response that runs a pack action names it: it runs that action of the pack here (another
    // PC gives it another run-time id), or nothing while no enabled pack has it.
    for ( auto& response : responses ) {
        for ( const auto& missing : linkPackSteps( &response ) ) {
            result.warnings.push_back( tr( "Response \"%1\" runs the pack action %2, which no "
                                           "enabled pack has: it runs nothing until that pack is "
                                           "enabled." )
                                           .arg( response.name, missing ) );
        }
    }
    if ( !repository_.save( actions, responses ) ) {
        result.errors.push_back( tr( "Failed to save actions to settings." ) );
        return result;
    }

    actions_ = std::move( actions );
    responses_ = std::move( responses );
    reportedUnapproved_.clear();
    forgetApprovalsOfRemovedResponses();
    result.ok = true;
    Q_EMIT actionsChanged();
    Q_EMIT responsesChanged();
    return result;
}

ActionsImportResult ActionsManager::importFromFile( const QString& path )
{
    ActionsImportResult result;
    ActionsConfigParser parser;
    const auto parsed = parser.parseFile( path );
    result.errors = parsed.errors;
    result.warnings = parsed.warnings;
    for ( const auto& warning : parsed.warnings ) {
        LOG_WARNING << "Imported actions file " << path.toStdString() << ": "
                    << warning.toStdString();
    }
    if ( !parsed.errors.isEmpty() ) {
        return result;
    }

    auto imported = importFromDefinitions( std::move( parsed.actions ),
                                           std::move( parsed.responses ) );
    imported.warnings = result.warnings + imported.warnings;
    return imported;
}

const QVector<ActionDefinition>& ActionsManager::actions() const
{
    return actions_;
}

const QVector<ResponseDefinition>& ActionsManager::responses() const
{
    return responses_;
}

const ActionDefinition* ActionsManager::findActionById( int id ) const
{
    const auto it = std::find_if( actions_.cbegin(), actions_.cend(),
                                  [ id ]( const ActionDefinition& action ) {
                                      return action.id == id;
                                  } );
    if ( it != actions_.cend() ) {
        return &( *it );
    }
    const auto* listed = packAction( id );
    return listed ? &listed->action : nullptr;
}

const ResponseDefinition* ActionsManager::findResponseById( int id ) const
{
    const auto it = std::find_if( responses_.cbegin(), responses_.cend(),
                                  [ id ]( const ResponseDefinition& response ) {
                                      return response.id == id;
                                  } );
    if ( it != responses_.cend() ) {
        return &( *it );
    }
    const auto* listed = packResponse( id );
    return listed ? &listed->response : nullptr;
}

const ResponseDefinition* ActionsManager::findResponseByName( const QString& name ) const
{
    const auto trimmedName = name.trimmed();
    if ( trimmedName.isEmpty() ) {
        return nullptr;
    }

    const auto it = std::find_if( responses_.cbegin(), responses_.cend(),
                                  [ &trimmedName ]( const ResponseDefinition& response ) {
                                      return response.name.compare( trimmedName, Qt::CaseInsensitive ) == 0;
                                  } );
    if ( it != responses_.cend() ) {
        return &( *it );
    }
    // Then the packs' (the user's first, as they are matched).
    if ( listedPackItems( responses_, packResponses_, packActionsGiveWay() ).isEmpty() ) {
        return nullptr;
    }
    const auto listed = std::find_if(
        packResponses_.cbegin(), packResponses_.cend(),
        [ &trimmedName ]( const ListedResponse& item ) {
            return item.response.name.compare( trimmedName, Qt::CaseInsensitive ) == 0;
        } );
    return listed == packResponses_.cend() ? nullptr : &listed->response;
}

int ActionsManager::nextActionId() const
{
    return nextDefinitionId( actions_ );
}

int ActionsManager::nextResponseId() const
{
    return nextDefinitionId( responses_ );
}

bool ActionsManager::createAction( ActionDefinition action, QString* errorMessage )
{
    if ( action.id <= 0 ) {
        action.id = nextActionId();
    }
    if ( action.id >= PackItemIdBase ) {
        setError(
            errorMessage,
            tr( "Action ids from %1 on are kept for configuration packs." ).arg( PackItemIdBase ) );
        return false;
    }
    action.order = static_cast<int>( actions_.size() );
    if ( !validateActionDefinition( action, errorMessage ) ) {
        return false;
    }
    if ( findActionById( action.id ) != nullptr ) {
        setError( errorMessage, tr( "Action id %1 already exists." ).arg( action.id ) );
        return false;
    }

    auto updatedActions = actions_;
    updatedActions.push_back( action );
    normalizeActionDefinitions( &updatedActions );
    if ( !repository_.save( updatedActions, responses_ ) ) {
        setError( errorMessage, tr( "Failed to save actions to settings." ) );
        return false;
    }

    const auto gaveWay = packActionsGiveWay();
    actions_ = std::move( updatedActions );
    Q_EMIT actionsChanged();
    // The packs' responses give way with their actions (E16c3).
    if ( packActionsGiveWay() != gaveWay ) {
        Q_EMIT responsesChanged();
    }
    return true;
}

bool ActionsManager::updateAction( int id, ActionDefinition action, QString* errorMessage )
{
    if ( const auto refusal = packItemRefusal( id, false ); !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    auto updatedActions = actions_;
    const auto it = std::find_if( updatedActions.begin(), updatedActions.end(),
                                  [ id ]( const ActionDefinition& candidate ) {
                                      return candidate.id == id;
                                  } );
    if ( it == updatedActions.end() ) {
        setError( errorMessage, tr( "Action id %1 was not found." ).arg( id ) );
        return false;
    }

    action.id = id;
    action.order = it->order;
    if ( !validateActionDefinition( action, errorMessage ) ) {
        return false;
    }
    *it = action;
    normalizeActionDefinitions( &updatedActions );
    if ( !repository_.save( updatedActions, responses_ ) ) {
        setError( errorMessage, tr( "Failed to save actions to settings." ) );
        return false;
    }

    actions_ = std::move( updatedActions );
    Q_EMIT actionsChanged();
    return true;
}

bool ActionsManager::deleteAction( int id, QString* errorMessage )
{
    if ( const auto refusal = packItemRefusal( id, false ); !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    auto updatedActions = actions_;
    const auto oldSize = updatedActions.size();
    updatedActions.erase( std::remove_if( updatedActions.begin(), updatedActions.end(),
                                          [ id ]( const ActionDefinition& action ) {
                                              return action.id == id;
                                          } ),
                          updatedActions.end() );
    if ( updatedActions.size() == oldSize ) {
        setError( errorMessage, tr( "Action id %1 was not found." ).arg( id ) );
        return false;
    }

    auto updatedResponses = responses_;
    for ( auto& response : updatedResponses ) {
        response.response.steps.erase(
            std::remove_if( response.response.steps.begin(), response.response.steps.end(),
                            [ id ]( const ResponseActionStep& step ) {
                                return step.runsAction() && step.actionId == id;
                            } ),
            response.response.steps.end() );
        syncResponseActionId( &response.response );
    }

    normalizeActionDefinitions( &updatedActions );
    normalizeResponseDefinitions( &updatedResponses );
    if ( !repository_.save( updatedActions, updatedResponses ) ) {
        setError( errorMessage, tr( "Failed to save actions to settings." ) );
        return false;
    }

    actions_ = std::move( updatedActions );
    responses_ = std::move( updatedResponses );
    Q_EMIT actionsChanged();
    Q_EMIT responsesChanged();
    return true;
}

bool ActionsManager::moveAction( int id, int offset, QString* errorMessage )
{
    if ( const auto refusal = packItemRefusal( id, false ); !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    auto updatedActions = actions_;
    const auto it = std::find_if( updatedActions.begin(), updatedActions.end(),
                                  [ id ]( const ActionDefinition& action ) {
                                      return action.id == id;
                                  } );
    if ( it == updatedActions.end() ) {
        setError( errorMessage, tr( "Action id %1 was not found." ).arg( id ) );
        return false;
    }

    const auto currentIndex = static_cast<int>( std::distance( updatedActions.begin(), it ) );
    const auto newIndex = qBound( 0, currentIndex + offset, updatedActions.size() - 1 );
    if ( newIndex == currentIndex ) {
        return true;
    }

    updatedActions.move( currentIndex, newIndex );
    normalizeActionDefinitions( &updatedActions );
    if ( !repository_.save( updatedActions, responses_ ) ) {
        setError( errorMessage, tr( "Failed to save actions to settings." ) );
        return false;
    }

    actions_ = std::move( updatedActions );
    Q_EMIT actionsChanged();
    return true;
}

bool ActionsManager::createResponse( ResponseDefinition response, QString* errorMessage,
                                     bool approveStartedPrograms )
{
    if ( response.id <= 0 ) {
        response.id = nextResponseId();
    }
    if ( response.id >= PackItemIdBase ) {
        setError( errorMessage, tr( "Response ids from %1 on are kept for configuration packs." )
                                    .arg( PackItemIdBase ) );
        return false;
    }
    response.order = static_cast<int>( responses_.size() );
    linkPackSteps( &response );
    if ( !validateResponseDefinition( response, errorMessage ) ) {
        return false;
    }
    if ( !validateResponseLinks( response, errorMessage ) ) {
        return false;
    }
    if ( findResponseById( response.id ) != nullptr ) {
        setError( errorMessage, tr( "Response id %1 already exists." ).arg( response.id ) );
        return false;
    }

    auto updatedResponses = responses_;
    updatedResponses.push_back( response );
    normalizeResponseDefinitions( &updatedResponses );
    if ( !repository_.save( actions_, updatedResponses ) ) {
        setError( errorMessage, tr( "Failed to save responses to settings." ) );
        return false;
    }

    responses_ = std::move( updatedResponses );
    // Approved only now that it is saved (#259b review round 2), as it was saved.
    if ( approveStartedPrograms ) {
        if ( const auto* saved = findResponseById( response.id ) ) {
            approveProcesses( *saved );
        }
    }
    Q_EMIT responsesChanged();
    return true;
}

bool ActionsManager::updateResponse( int id, ResponseDefinition response, QString* errorMessage,
                                     bool approveStartedPrograms )
{
    if ( const auto refusal = packItemRefusal( id, true ); !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    auto updatedResponses = responses_;
    const auto it = std::find_if( updatedResponses.begin(), updatedResponses.end(),
                                  [ id ]( const ResponseDefinition& candidate ) {
                                      return candidate.id == id;
                                  } );
    if ( it == updatedResponses.end() ) {
        setError( errorMessage, tr( "Response id %1 was not found." ).arg( id ) );
        return false;
    }

    response.id = id;
    response.order = it->order;
    linkPackSteps( &response );
    if ( !validateResponseDefinition( response, errorMessage ) ) {
        return false;
    }
    if ( !validateResponseLinks( response, errorMessage ) ) {
        return false;
    }
    *it = response;
    normalizeResponseDefinitions( &updatedResponses );
    if ( !repository_.save( actions_, updatedResponses ) ) {
        setError( errorMessage, tr( "Failed to save responses to settings." ) );
        return false;
    }

    responses_ = std::move( updatedResponses );
    // Approved only now that it is saved (#259b review round 2), as it was saved.
    if ( approveStartedPrograms ) {
        if ( const auto* saved = findResponseById( id ) ) {
            approveProcesses( *saved );
        }
    }
    Q_EMIT responsesChanged();
    return true;
}

std::optional<int> ActionsManager::duplicateResponse( int id, QString* errorMessage )
{
    const auto* source = findResponseById( id );
    if ( source == nullptr ) {
        setError( errorMessage, tr( "Response id %1 was not found." ).arg( id ) );
        return std::nullopt;
    }
    auto duplicate = *source;
    duplicate.id = nextResponseId();
    duplicate.name = duplicate.name.isEmpty() ? tr( "Response %1" ).arg( duplicate.id )
                                              : tr( "%1 Copy" ).arg( duplicate.name );
    // The approval goes with the copy only for the same commands the user allowed.
    const bool carries = processApprovalCarries( *source, duplicate );
    const auto copyId = duplicate.id;
    if ( !createResponse( std::move( duplicate ), errorMessage, carries ) ) {
        return std::nullopt;
    }
    LOG_INFO << "Response duplicated id=" << id << " copy=" << copyId
             << " approvalCarried=" << carries;
    return copyId;
}

bool ActionsManager::processApprovalCarries( const ResponseDefinition& source,
                                             const ResponseDefinition& copy ) const
{
    const auto fingerprint = responseProcessFingerprint( source );
    return !fingerprint.isEmpty() && processesApproved( source )
           && responseProcessFingerprint( copy ) == fingerprint;
}

void ActionsManager::forgetApprovalsOfRemovedResponses()
{
    QSet<int> kept;
    for ( const auto& response : responses_ ) {
        kept.insert( response.id );
    }
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.beginGroup( QStringLiteral( "Actions/processApprovals" ) );
    // The user's approvals are the group's own keys; the packs' are under the "pack" group.
    const auto keys = settings.childKeys();
    settings.endGroup();
    for ( const auto& key : keys ) {
        bool isId = false;
        const auto id = key.toInt( &isId );
        if ( isId && kept.contains( id ) ) {
            continue;
        }
        settings.remove( QStringLiteral( "Actions/processApprovals/%1" ).arg( key ) );
        LOG_INFO << "Response process approval forgotten id=" << key.toStdString()
                 << " (no such response any more)";
    }
}

bool ActionsManager::deleteResponse( int id, QString* errorMessage )
{
    if ( const auto refusal = packItemRefusal( id, true ); !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    auto updatedResponses = responses_;
    const auto oldSize = updatedResponses.size();
    updatedResponses.erase( std::remove_if( updatedResponses.begin(), updatedResponses.end(),
                                            [ id ]( const ResponseDefinition& response ) {
                                                return response.id == id;
                                            } ),
                            updatedResponses.end() );
    if ( updatedResponses.size() == oldSize ) {
        setError( errorMessage, tr( "Response id %1 was not found." ).arg( id ) );
        return false;
    }

    normalizeResponseDefinitions( &updatedResponses );
    if ( !repository_.save( actions_, updatedResponses ) ) {
        setError( errorMessage, tr( "Failed to save responses to settings." ) );
        return false;
    }

    // A new response may get this id: it asks again before it starts programs (#259b).
    PersistentInfo::getSettings( app_settings{} ).remove( processApprovalKey( id ) );
    responses_ = std::move( updatedResponses );
    Q_EMIT responsesChanged();
    return true;
}

bool ActionsManager::moveResponse( int id, int offset, QString* errorMessage )
{
    if ( const auto refusal = packItemRefusal( id, true ); !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    auto updatedResponses = responses_;
    const auto it = std::find_if( updatedResponses.begin(), updatedResponses.end(),
                                  [ id ]( const ResponseDefinition& response ) {
                                      return response.id == id;
                                  } );
    if ( it == updatedResponses.end() ) {
        setError( errorMessage, tr( "Response id %1 was not found." ).arg( id ) );
        return false;
    }

    const auto currentIndex = static_cast<int>( std::distance( updatedResponses.begin(), it ) );
    const auto newIndex = qBound( 0, currentIndex + offset, updatedResponses.size() - 1 );
    if ( newIndex == currentIndex ) {
        return true;
    }

    updatedResponses.move( currentIndex, newIndex );
    normalizeResponseDefinitions( &updatedResponses );
    if ( !repository_.save( actions_, updatedResponses ) ) {
        setError( errorMessage, tr( "Failed to save responses to settings." ) );
        return false;
    }

    responses_ = std::move( updatedResponses );
    Q_EMIT responsesChanged();
    return true;
}

bool ActionsManager::setResponseEnabled( int id, bool enabled )
{
    auto updatedResponses = responses_;
    auto it = std::find_if( updatedResponses.begin(), updatedResponses.end(),
                            [ id ]( const ResponseDefinition& response ) {
                                return response.id == id;
                            } );
    if ( it == updatedResponses.end() ) {
        // A pack's response: on or off is the user's state, kept per pack and item (E16c3).
        if ( packResponse( id ) == nullptr ) {
            return false;
        }
        for ( auto& listed : packResponses_ ) {
            if ( listed.response.id == id && listed.response.enabled != enabled ) {
                listed.response.enabled = enabled;
                PersistentInfo::getSettings( app_settings{} )
                    .setValue( packKey( listed.packId, "on", listed.localId ), enabled );
                Q_EMIT responsesChanged();
            }
        }
        return true;
    }
    if ( it->enabled == enabled ) {
        return true;
    }
    it->enabled = enabled;
    if ( !repository_.save( actions_, updatedResponses ) ) {
        LOG_WARNING << "Failed to save response state for id " << id;
        return false;
    }
    responses_ = std::move( updatedResponses );
    Q_EMIT responsesChanged();
    return true;
}

bool ActionsManager::autoResponsesEnabled() const
{
    return autoResponsesEnabled_;
}

void ActionsManager::setAutoResponsesEnabled( bool enabled )
{
    if ( autoResponsesEnabled_ == enabled ) {
        return;
    }
    autoResponsesEnabled_ = enabled;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.setValue( "Actions/autoResponsesEnabled", enabled );
    Q_EMIT autoResponsesEnabledChanged( enabled );
}

void ActionsManager::setPackItems( const QVector<PackActionItems>& packs )
{
    packSources_ = packs;
    applyPackItems();
}

void ActionsManager::applyPackItems()
{
    // The configuration is loaded again: an unapproved response is reported again once.
    reportedUnapproved_.clear();
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    QVector<ListedAction> actions;
    QVector<ListedResponse> responses;
    QSet<int> actionIds; // the user's and those given: a pack item never takes one
    QSet<int> responseIds;
    for ( const auto& action : actions_ ) {
        actionIds.insert( action.id );
    }
    for ( const auto& response : responses_ ) {
        responseIds.insert( response.id );
    }
    for ( const auto& pack : packSources_ ) {
        QHash<int, int> runtime; // the pack's action id -> its run-time id
        for ( const auto& action : pack.actions ) {
            ListedAction listed{ action, pack.packId, pack.packName, action.id };
            listed.action.id = packItemId( settings, pack.packId, false, action.id, &actionIds );
            runtime.insert( action.id, listed.action.id );
            actions.append( listed );
        }
        // A pack response runs its own pack's actions only (the pack check refuses other links;
        // one that is not there runs nothing).
        const auto relink = [ &runtime ]( int localId ) { return runtime.value( localId, -1 ); };
        for ( const auto& response : pack.responses ) {
            ListedResponse listed{ response, pack.packId, pack.packName, response.id };
            listed.response.id
                = packItemId( settings, pack.packId, true, response.id, &responseIds );
            auto& run = listed.response.response;
            if ( run.hasActionId && run.actionId >= 0 ) {
                run.actionId = relink( run.actionId );
            }
            for ( auto& step : run.steps ) {
                if ( !step.runsAction() ) {
                    continue;
                }
                step.actionId = relink( step.actionId );
                step.packAction.clear();
            }
            // Every pack response starts off: it sends to a device without a click.
            listed.response.enabled
                = settings.value( packKey( pack.packId, "on", response.id ), false ).toBool();
            responses.append( listed );
        }
    }
    packActions_ = std::move( actions );
    packResponses_ = std::move( responses );
    ++packGeneration_;
    // The user's responses that run pack actions follow (the packs' run-time ids, or nothing while
    // a pack is disabled); what is saved keeps their names.
    for ( auto& response : responses_ ) {
        linkPackSteps( &response );
    }
    LOG_INFO << "Pack actions applied actions=" << packActions_.size()
             << " responses=" << packResponses_.size();
    if ( actions_.size() + packActions_.size() > MaxListedActionItems
         || responses_.size() + packResponses_.size() > MaxListedActionItems ) {
        LOG_WARNING << "Pack actions or responses not listed: own actions=" << actions_.size()
                    << " responses=" << responses_.size() << " limit=" << MaxListedActionItems;
    }
    Q_EMIT actionsChanged();
    Q_EMIT responsesChanged();
}

QVector<ListedAction> ActionsManager::packActions() const
{
    return listedPackItems( actions_, packActions_ );
}

QVector<ListedResponse> ActionsManager::packResponses() const
{
    return listedPackItems( responses_, packResponses_, packActionsGiveWay() );
}

const ListedAction* ActionsManager::packAction( int id ) const
{
    if ( id < PackItemIdBase || listedPackItems( actions_, packActions_ ).isEmpty() ) {
        return nullptr;
    }
    const auto it
        = std::find_if( packActions_.cbegin(), packActions_.cend(),
                        [ id ]( const ListedAction& listed ) { return listed.action.id == id; } );
    return it == packActions_.cend() ? nullptr : &( *it );
}

const ListedResponse* ActionsManager::packResponse( int id ) const
{
    if ( id < PackItemIdBase
         || listedPackItems( responses_, packResponses_, packActionsGiveWay() ).isEmpty() ) {
        return nullptr;
    }
    const auto it = std::find_if(
        packResponses_.cbegin(), packResponses_.cend(),
        [ id ]( const ListedResponse& listed ) { return listed.response.id == id; } );
    return it == packResponses_.cend() ? nullptr : &( *it );
}

QVector<ResponseDefinition> ActionsManager::effectiveResponses() const
{
    auto responses = responses_;
    for ( const auto& listed : packResponses() ) {
        responses.append( listed.response );
    }
    return responses;
}

std::optional<int> ActionsManager::resolvePackAction( const QString& namespacedId ) const
{
    const auto parts = splitNamespacedId( namespacedId );
    if ( !parts ) {
        return std::nullopt;
    }
    for ( const auto& listed : packActions() ) {
        if ( listed.packId == parts->first && listed.localId == parts->second ) {
            return listed.action.id;
        }
    }
    return std::nullopt;
}

std::optional<int> ActionsManager::resolvePackResponse( const QString& namespacedId ) const
{
    const auto parts = splitNamespacedId( namespacedId );
    if ( !parts ) {
        return std::nullopt;
    }
    for ( const auto& listed : packResponses() ) {
        if ( listed.packId == parts->first && listed.localId == parts->second ) {
            return listed.response.id;
        }
    }
    return std::nullopt;
}

int ActionsManager::setPackResponsesEnabled( const QString& packId, bool enabled )
{
    if ( listedPackItems( responses_, packResponses_, packActionsGiveWay() ).isEmpty() ) {
        return 0;
    }
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    int changed = 0;
    for ( auto& listed : packResponses_ ) {
        if ( listed.packId == packId && listed.response.enabled != enabled ) {
            listed.response.enabled = enabled;
            settings.setValue( packKey( listed.packId, "on", listed.localId ), enabled );
            ++changed;
        }
    }
    if ( changed > 0 ) {
        LOG_INFO << "Pack responses turned " << ( enabled ? "on" : "off" )
                 << " pack=" << packId.toStdString() << " count=" << changed;
        Q_EMIT responsesChanged();
    }
    return changed;
}

std::optional<int> ActionsManager::copyPackAction( int id, QString* errorMessage )
{
    const auto* listed = packAction( id );
    if ( listed == nullptr ) {
        setError( errorMessage, tr( "There is no pack action %1." ).arg( id ) );
        return std::nullopt;
    }
    auto copy = listed->action;
    copy.id = nextActionId();
    if ( copy.id >= PackItemIdBase ) {
        setError( errorMessage,
                  tr( "There is no free action id below %1." ).arg( PackItemIdBase ) );
        return std::nullopt;
    }
    copy.order = static_cast<int>( actions_.size() );
    auto updatedActions = actions_;
    updatedActions.push_back( copy );
    normalizeActionDefinitions( &updatedActions );
    if ( !repository_.save( updatedActions, responses_ ) ) {
        setError( errorMessage, tr( "Failed to save actions to settings." ) );
        return std::nullopt;
    }
    const auto gaveWay = packActionsGiveWay();
    actions_ = std::move( updatedActions );
    LOG_INFO << "Pack action copied pack=" << listed->packId.toStdString()
             << " local=" << listed->localId << " id=" << copy.id;
    Q_EMIT actionsChanged();
    if ( packActionsGiveWay() != gaveWay ) {
        Q_EMIT responsesChanged();
    }
    return copy.id;
}

std::optional<int> ActionsManager::copyPackResponse( int id, QString* errorMessage )
{
    const auto* listed = packResponse( id );
    if ( listed == nullptr ) {
        setError( errorMessage, tr( "There is no pack response %1." ).arg( id ) );
        return std::nullopt;
    }
    // The pack actions it runs become the user's too, so the copy runs the user's own actions.
    auto updatedActions = actions_;
    bool idsLeft = true;
    QHash<int, int> copies; // pack action run-time id -> its copy's id
    const auto copyLink = [ & ]( int actionId ) {
        const auto* action = actionId >= 0 ? packAction( actionId ) : nullptr;
        if ( action == nullptr ) {
            return actionId;
        }
        if ( !copies.contains( actionId ) ) {
            auto copy = action->action;
            copy.id = nextDefinitionId( updatedActions );
            idsLeft = idsLeft && copy.id < PackItemIdBase;
            copy.order = static_cast<int>( updatedActions.size() );
            updatedActions.push_back( copy );
            copies.insert( actionId, copy.id );
        }
        return copies.value( actionId );
    };
    auto response = listed->response;
    auto& run = response.response;
    if ( run.hasActionId ) {
        run.actionId = copyLink( run.actionId );
    }
    for ( auto& step : run.steps ) {
        if ( !step.runsAction() ) {
            continue;
        }
        step.actionId = copyLink( step.actionId );
        step.packAction.clear();
    }
    response.id = nextResponseId();
    response.order = static_cast<int>( responses_.size() );
    // The copy starts off, as the pack's response did: while both are on, both would answer.
    response.enabled = false;
    if ( !idsLeft || response.id >= PackItemIdBase ) {
        setError( errorMessage, tr( "There is no free id below %1." ).arg( PackItemIdBase ) );
        return std::nullopt;
    }
    // The pack's trust approval of these exact commands goes with the copy (#259b review round
    // 2); otherwise the copy runs none of its steps until they are allowed.
    const bool carries = processApprovalCarries( listed->response, response );
    auto updatedResponses = responses_;
    updatedResponses.push_back( response );
    normalizeActionDefinitions( &updatedActions );
    normalizeResponseDefinitions( &updatedResponses );
    if ( !repository_.save( updatedActions, updatedResponses ) ) {
        setError( errorMessage, tr( "Failed to save responses to settings." ) );
        return std::nullopt;
    }
    LOG_INFO << "Pack response copied pack=" << listed->packId.toStdString()
             << " local=" << listed->localId << " id=" << response.id
             << " actions=" << copies.size() << " approvalCarried=" << carries;
    actions_ = std::move( updatedActions );
    responses_ = std::move( updatedResponses );
    if ( carries ) {
        if ( const auto* saved = findResponseById( response.id ) ) {
            approveProcesses( *saved );
        }
    }
    if ( !copies.isEmpty() ) {
        Q_EMIT actionsChanged();
    }
    Q_EMIT responsesChanged();
    return response.id;
}

bool ActionsManager::processesApproved( const ResponseDefinition& response ) const
{
    if ( responseProcessFingerprint( response ).isEmpty() ) {
        return true;
    }
    if ( response.id >= PackItemIdBase ) {
        // A pack's response: approved when the user trusted the pack with these programs.
        const auto* listed = packResponse( response.id );
        return listed != nullptr
               && approvalHolds( packProcessApprovalKey( listed->packId, listed->localId ),
                                 response );
    }
    return approvalHolds( processApprovalKey( response.id ), response );
}

void ActionsManager::approveProcesses( const ResponseDefinition& response )
{
    const auto fingerprint = responseProcessFingerprint( response );
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    if ( fingerprint.isEmpty() ) {
        settings.remove( processApprovalKey( response.id ) );
        return;
    }
    settings.setValue( processApprovalKey( response.id ), fingerprint );
    reportedUnapproved_.clear();
    LOG_INFO << "Response processes approved id=" << response.id
             << " programs=" << responseProcessPrograms( response ).join( ", " ).toStdString();
}

void ActionsManager::approvePackProcesses( const QString& packId,
                                           const QVector<ResponseDefinition>& responses )
{
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    reportedUnapproved_.clear();
    for ( const auto& response : responses ) {
        const auto fingerprint = responseProcessFingerprint( response );
        if ( !fingerprint.isEmpty() ) {
            settings.setValue( packProcessApprovalKey( packId, response.id ), fingerprint );
            LOG_INFO << "Pack response processes approved pack=" << packId.toStdString()
                     << " local=" << response.id;
        }
    }
}

QVector<ResponseDefinition>
ActionsManager::unapprovedPackProcesses( const QString& packId,
                                         const QVector<ResponseDefinition>& responses ) const
{
    QVector<ResponseDefinition> unapproved;
    for ( const auto& response : responses ) {
        if ( !approvalHolds( packProcessApprovalKey( packId, response.id ), response ) ) {
            unapproved.append( response );
        }
    }
    return unapproved;
}

bool ActionsManager::takeUnapprovedReport( const ResponseDefinition& response )
{
    const auto key = QStringLiteral( "%1:%2" ).arg( QString::number( response.id ),
                                                    responseProcessFingerprint( response ) );
    if ( reportedUnapproved_.contains( key ) ) {
        return false;
    }
    reportedUnapproved_.insert( key );
    return true;
}

bool ActionsManager::takeRefusedReport( const ResponseDefinition& response )
{
    const auto key = QStringLiteral( "refused:%1:%2" )
                         .arg( QString::number( response.id ), responseProcessFingerprint( response ) );
    if ( reportedUnapproved_.contains( key ) ) {
        return false;
    }
    reportedUnapproved_.insert( key );
    return true;
}

CommanderResult executeResponseSaveRequest( const CommanderRequest& request )
{
    const bool update = request.action == CommanderAction::UpdateResponse;
    if ( !update && request.action != CommanderAction::CreateResponse ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 QStringLiteral( "Not a response create or update request." ) );
    }
    if ( update && !request.entityId ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 QStringLiteral( "Missing response id." ) );
    }
    QString errorMessage;
    const auto response = responseDefinitionFromVariantMap( request.definitionPayload, &errorMessage );
    if ( !errorMessage.isEmpty() ) {
        return commanderFailure( CommanderResultCode::InvalidRequest, errorMessage );
    }
    // The approval is stored only once the save succeeded (createResponse / updateResponse).
    const bool approveSavedProcesses
        = request.definitionPayload.value( QStringLiteral( "approve_processes" ) ).toBool();
    auto& manager = ActionsManager::instance();
    const bool saved
        = update ? manager.updateResponse( *request.entityId, response, &errorMessage,
                                           approveSavedProcesses )
                 : manager.createResponse( response, &errorMessage, approveSavedProcesses );
    if ( !saved ) {
        return commanderFailure( CommanderResultCode::ExecutionFailed, errorMessage );
    }
    return commanderSuccess();
}
