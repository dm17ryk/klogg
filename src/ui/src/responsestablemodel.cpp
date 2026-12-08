#include "responsestablemodel.h"

#include "actionsmanager.h"

namespace {
QString truncateText( const QString& text, int maxLength )
{
    if ( text.size() <= maxLength ) {
        return text;
    }
    return text.left( maxLength ) + "...";
}
} // namespace

ResponsesTableModel::ResponsesTableModel( QObject* parent )
    : QAbstractTableModel( parent )
{
}

int ResponsesTableModel::rowCount( const QModelIndex& parent ) const
{
    if ( parent.isValid() ) {
        return 0;
    }
    return static_cast<int>( responses_.size() );
}

int ResponsesTableModel::columnCount( const QModelIndex& parent ) const
{
    if ( parent.isValid() ) {
        return 0;
    }
    return 4;
}

QVariant ResponsesTableModel::data( const QModelIndex& index, int role ) const
{
    const int row = index.row();
    const int rowCount = static_cast<int>( responses_.size() );
    if ( !index.isValid() || row < 0 || row >= rowCount ) {
        return {};
    }

    const auto& response = responses_.at( row );
    if ( role == ResponseIdRole ) {
        return response.id;
    }
    const auto& origin = origins_.at( row );
    if ( role == PackIdRole ) {
        return origin.packId;
    }
    if ( role == NamespacedIdRole ) {
        return origin.packId.isEmpty() ? QString{}
                                       : namespacedItemId( origin.packId, origin.localId );
    }
    if ( role == MatchValueRole ) {
        return response.match.value;
    }
    if ( role == MatchTypeRole ) {
        return static_cast<int>( response.match.type );
    }
    if ( role == Qt::ToolTipRole ) {
        // A pack's response: its pack and the name it has on every PC; on or off is yours, and
        // it starts off (E16c3).
        return origin.packId.isEmpty()
                   ? tooltipForResponse( response )
                   : tr( "Pack: %1 (%2), read only: copy it to make it yours; on or off is yours" )
                             .arg( origin.packName,
                                   namespacedItemId( origin.packId, origin.localId ) )
                         + '\n' + tooltipForResponse( response );
    }

    switch ( index.column() ) {
    case 0:
        if ( role == Qt::DisplayRole ) {
            return response.id;
        }
        if ( role == Qt::TextAlignmentRole ) {
            return Qt::AlignCenter;
        }
        break;
    case 1:
        if ( role == Qt::CheckStateRole ) {
            return response.enabled ? Qt::Checked : Qt::Unchecked;
        }
        if ( role == Qt::TextAlignmentRole ) {
            return Qt::AlignCenter;
        }
        break;
    case 2:
        if ( role == Qt::DisplayRole ) {
            // A response that starts programs says so (#259b), and one a refused process step, or
            // (#322) a step of an unknown kind, keeps from running at all says that instead.
            const auto name
                = !responseProcessRefusal( response ).isEmpty()
                      ? tr( "%1 [cannot run: a step is refused]" ).arg( response.name )
                  : responseProcessPrograms( response ).isEmpty()
                      ? response.name
                      : tr( "%1 [starts programs]" ).arg( response.name );
            return origin.packId.isEmpty() ? name
                                           : QStringLiteral( "%1 (%2)" ).arg( name, origin.packName );
        }
        break;
    case 3:
        if ( role == Qt::DisplayRole ) {
            return previewMatch( response.match );
        }
        break;
    default:
        break;
    }

    return {};
}

QVariant ResponsesTableModel::headerData( int section,
                                          Qt::Orientation orientation,
                                          int role ) const
{
    if ( orientation != Qt::Horizontal || role != Qt::DisplayRole ) {
        return {};
    }
    switch ( section ) {
    case 0:
        return tr( "Id" );
    case 1:
        return tr( "Enabled" );
    case 2:
        return tr( "Response" );
    case 3:
        return tr( "Match" );
    default:
        return {};
    }
}

Qt::ItemFlags ResponsesTableModel::flags( const QModelIndex& index ) const
{
    if ( !index.isValid() ) {
        return Qt::NoItemFlags;
    }
    if ( index.column() == 1 ) {
        return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable;
    }
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}

bool ResponsesTableModel::setData( const QModelIndex& index, const QVariant& value, int role )
{
    const int row = index.row();
    const int rowCount = static_cast<int>( responses_.size() );
    if ( !index.isValid() || row < 0 || row >= rowCount ) {
        return false;
    }
    if ( index.column() != 1 || role != Qt::CheckStateRole ) {
        return false;
    }

    const bool enabled = value.toInt() == Qt::Checked;
    auto& response = responses_[ row ];
    if ( response.enabled == enabled ) {
        return true;
    }
    if ( !ActionsManager::instance().setResponseEnabled( response.id, enabled ) ) {
        return false;
    }
    response.enabled = enabled;
    Q_EMIT dataChanged( index, index, { Qt::CheckStateRole } );
    return true;
}

void ResponsesTableModel::refresh()
{
    beginResetModel();
    responses_.clear();
    origins_.clear();
    const auto& responses = ActionsManager::instance().responses();
    responses_.reserve( responses.size() );
    for ( const auto& response : responses ) {
        if ( !response.hidden ) {
            responses_.push_back( response );
            origins_.push_back( {} );
        }
    }
    // Then the enabled packs' (E16c3), matched after the user's.
    for ( const auto& listed : ActionsManager::instance().packResponses() ) {
        if ( !listed.response.hidden ) {
            responses_.push_back( listed.response );
            origins_.push_back( { listed.packId, listed.packName, listed.localId } );
        }
    }
    endResetModel();
}

const ResponseDefinition* ResponsesTableModel::responseAt( int row ) const
{
    if ( row < 0 || row >= responses_.size() ) {
        return nullptr;
    }
    return &responses_.at( row );
}

ResponsesTableModel::Origin ResponsesTableModel::originAt( int row ) const
{
    return row < 0 || row >= origins_.size() ? Origin{} : origins_.at( row );
}

QString ResponsesTableModel::previewMatch( const ResponseMatchDefinition& match ) const
{
    return truncateText( match.value, 64 );
}

QString ResponsesTableModel::tooltipForResponse( const ResponseDefinition& response ) const
{
    QString tooltip = tr( "Id: %1" ).arg( response.id );
    if ( !response.description.isEmpty() ) {
        tooltip.append( '\n' );
        tooltip.append( response.description );
    }
    if ( !tooltip.isEmpty() ) {
        tooltip.append( '\n' );
    }
    tooltip.append( tr( "Match: %1 (%2)" )
                        .arg( response.match.value,
                              responseMatchTypeToString( response.match.type ) ) );
    // Saved-action steps are counted; inline steps (#259) are listed with what they send.
    const auto steps = effectiveResponseSteps( response.response );
    QStringList inlineSteps;
    qsizetype linkedActions = 0;
    for ( const auto& step : steps ) {
        if ( step.isInline() ) {
            inlineSteps.append( tr( "Inline: %1" ).arg( truncateText( step.inlineAction.value, 64 ) ) );
        }
        else if ( step.runsAction() ) {
            ++linkedActions;
        }
    }
    // The programs it starts (#259b), first: they run on this computer.
    const auto programs = responseProcessPrograms( response );
    if ( !programs.isEmpty() ) {
        tooltip.append( '\n' );
        tooltip.append( tr( "Starts programs: %1" ).arg( programs.join( QStringLiteral( ", " ) ) ) );
    }
    // Review round 6: why it runs none of its steps, until the step is fixed in Edit Response.
    if ( const auto refusal = responseProcessRefusal( response ); !refusal.isEmpty() ) {
        tooltip.append( '\n' );
        tooltip.append( tr( "Cannot run, none of its steps runs: %1" ).arg( refusal ) );
    }
    if ( linkedActions == 0 && response.response.hasActionId ) {
        linkedActions = 1;
    }
    if ( linkedActions > 0 ) {
        tooltip.append( '\n' );
        tooltip.append( tr( "Linked actions: %1" ).arg( linkedActions ) );
    }
    for ( const auto& inlineStep : inlineSteps ) {
        tooltip.append( '\n' );
        tooltip.append( inlineStep );
    }
    if ( !response.response.comment.isEmpty() ) {
        tooltip.append( '\n' );
        tooltip.append( tr( "Comment: %1" ).arg( response.response.comment ) );
    }
    tooltip.append( '\n' );
    tooltip.append( tr( "Linebreak: %1" ).arg( response.response.linebreak ? tr( "yes" )
                                                                           : tr( "no" ) ) );
    tooltip.append( '\n' );
    tooltip.append( tr( "Timestamp: %1" ).arg( response.response.timestamp ? tr( "yes" )
                                                                            : tr( "no" ) ) );
    tooltip.append( '\n' );
    tooltip.append( tr( "Snapshot: %1" ).arg( response.response.snapshot ? tr( "yes" )
                                                                          : tr( "no" ) ) );
    tooltip.append( '\n' );
    tooltip.append( tr( "Stop communication: %1" )
                        .arg( response.response.stopCommunication ? tr( "yes" )
                                                                  : tr( "no" ) ) );
    return tooltip;
}
