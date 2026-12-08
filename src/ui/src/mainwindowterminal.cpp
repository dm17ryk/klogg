// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: the shared Commander route of read-only terminal inspection. GUI controls, the CLI,
// native MCP and Python all reach the session through commanderTerminal().
#include "mainwindow.h"

#include "crawlerwidget.h"
#include "log.h"
#include "streamsession.h"
#include "uiautomation.h"
#ifdef KLOGG_ENABLE_TERMINAL
// The view needs the terminal model, which only a terminal build has.
#include "terminalscreenview.h"
#endif

#include <QAction>
#include <QCoreApplication>
#include <QPointer>
#include <QStatusBar>

#include <QJsonDocument>
#include <QJsonObject>

namespace {
CommanderResult terminalFailure( CommanderResultCode code, const QString& reason,
                                 const QString& message, const QVariantMap& state = {} )
{
    auto result = commanderFailure( code, message );
    result.payload.insert( QStringLiteral( "reason" ), reason );
    if ( !state.isEmpty() )
        result.payload.insert( QStringLiteral( "state" ), state );
    return result;
}
} // namespace

#ifndef KLOGG_ENABLE_TERMINAL

CommanderResult MainWindow::commanderTerminal( const CommanderRequest& request )
{
    LOG_DEBUG << "Terminal request refused: feature disabled, action="
              << commanderActionToString( request.action );
    return terminalFailure( CommanderResultCode::ExecutionFailed,
                            QStringLiteral( "feature_disabled" ),
                            tr( "This build has no terminal inspection." ) );
}

void MainWindow::createTerminalActions() {}
void MainWindow::updateTerminalActions() {}
void MainWindow::updateTerminalPresentation( CrawlerWidget* ) {}
void MainWindow::updateTerminalPresentationsForPath( const QString& ) {}
CommanderResult MainWindow::runTerminalGuiRequest( CrawlerWidget*, CommanderRequest request )
{
    return commanderTerminal( request );
}

#else

namespace {
QString hexColor( quint32 rgb )
{
    return QStringLiteral( "#%1" ).arg( rgb, 6, 16, QLatin1Char( '0' ) );
}

// Stable reasons for terminal results; the message is for people, the reason for automation.
QString reasonFor( const terminal::Result& result )
{
    switch ( result.status ) {
    case terminal::Status::StaleGeneration:
        return QStringLiteral( "stale_generation" );
    case terminal::Status::StaleRevision:
        return QStringLiteral( "stale_revision" );
    case terminal::Status::ResourceLimit:
        return QStringLiteral( "resource_limit" );
    case terminal::Status::WrongThread:
        return QStringLiteral( "wrong_thread" );
    default:
        return result.reason.isEmpty() ? QStringLiteral( "invalid_request" ) : result.reason;
    }
}

QVariantMap attachmentPayload( const terminal::AttachmentState& state )
{
    return {
        { QStringLiteral( "attachmentId" ), state.attachmentId },
        { QStringLiteral( "lifecycle" ), terminal::lifecycleName( state.lifecycle ) },
        { QStringLiteral( "complete" ), state.complete },
        { QStringLiteral( "reason" ), state.reason },
        { QStringLiteral( "revision" ), QString::number( state.revision ) },
        { QStringLiteral( "connectionGeneration" ), QString::number( state.epoch.generation ) },
        { QStringLiteral( "columns" ), state.size.columns },
        { QStringLiteral( "rows" ), state.size.rows },
        // Bytes since the attachment started; not capture-file positions.
        { QStringLiteral( "admittedBytes" ), QString::number( state.admittedBytes ) },
        { QStringLiteral( "consumedBytes" ), QString::number( state.consumedBytes ) },
        { QStringLiteral( "pendingBytes" ), QString::number( state.retainedBytes ) },
        { QStringLiteral( "suppressedReplyBytes" ), QString::number( state.suppressedReplyBytes ) }
    };
}

QVariantMap statePayload( const StreamSession& session, const QString& tabId )
{
    const auto status = session.terminalStatus();
    const auto epoch = session.terminalEpoch();
    QVariantMap state{ { QStringLiteral( "supported" ), true },
                       { QStringLiteral( "tabId" ), tabId },
                       { QStringLiteral( "mode" ),
                         status.requested ? QStringLiteral( "inspect" ) : QStringLiteral( "log" ) },
                       // UT03a: typing goes to the device only while armed.
                       { QStringLiteral( "inputEnabled" ),
                         status.inputState == StreamSession::TerminalInputState::Armed },
                       { QStringLiteral( "inputState" ),
                         StreamSession::terminalInputStateName( status.inputState ) },
                       { QStringLiteral( "inputPermitted" ), status.inputPermitted },
                       { QStringLiteral( "lastInputRefusal" ), status.lastInputRefusal },
                       { QStringLiteral( "discardedInputBytes" ),
                         QString::number( status.discardedInputBytes ) },
                       { QStringLiteral( "repliesSuppressed" ), true },
                       { QStringLiteral( "connected" ), session.isConnectionOpen() },
                       { QStringLiteral( "endpointId" ), epoch.endpointId },
                       { QStringLiteral( "connectionGeneration" ),
                         QString::number( epoch.generation ) },
                       { QStringLiteral( "automationPermitted" ), status.automationPermitted } };
    state.insert( QStringLiteral( "attachment" ),
                  status.attachment ? QVariant( attachmentPayload( *status.attachment ) )
                                    : QVariant() );
    return state;
}

QVariantMap cellPayload( const terminal::Cell& cell )
{
    // Concealed cells never carry their text.
    return { { QStringLiteral( "text" ), cell.conceal ? QString() : cell.text },
             { QStringLiteral( "width" ), cell.width },
             { QStringLiteral( "fg" ), hexColor( cell.foreground ) },
             { QStringLiteral( "bg" ), hexColor( cell.background ) },
             { QStringLiteral( "bold" ), cell.bold },
             { QStringLiteral( "italic" ), cell.italic },
             { QStringLiteral( "underline" ), cell.underline },
             { QStringLiteral( "reverse" ), cell.reverse },
             { QStringLiteral( "conceal" ), cell.conceal } };
}

constexpr int DefaultPageCells = 200;
constexpr int MaxPageCells = terminal::TerminalEmulator::MaxPageCells;
constexpr qsizetype MaxPageBytes = 1024 * 1024;
} // namespace

CommanderResult MainWindow::commanderTerminal( const CommanderRequest& request )
{
    const auto action = commanderActionToString( request.action );
    auto* crawler = commanderTargetCrawler( request );
    auto* session = streamSessionForCrawler( crawler );
    if ( session == nullptr ) {
        LOG_DEBUG << "Terminal request refused: action=" << action
                  << " crawler=" << ( crawler != nullptr );
        return crawler == nullptr
                   ? terminalFailure( CommanderResultCode::NotFound, QStringLiteral( "not_found" ),
                                      tr( "Requested tab was not found." ) )
                   : terminalFailure( CommanderResultCode::InvalidRequest,
                                      QStringLiteral( "not_a_session" ),
                                      tr( "Terminal inspection needs a serial session tab; file "
                                          "tabs show their log only." ) );
    }
    const auto tabId = actionsTabIdForSession( session );
    const auto& fields = request.terminal;
    // GUI controls call this route with the gui origin set by the GUI dispatcher; every other
    // transport is automation and needs the runtime permission for display changes.
    const bool automated = request.origin != CommanderOriginGui;
    const auto stateNow = [ & ] { return statePayload( *session, tabId ); };
    const auto refused = [ & ]( const terminal::Result& result ) {
        LOG_DEBUG << "Terminal request refused: action=" << action
                  << " reason=" << reasonFor( result );
        const auto code = result.status == terminal::Status::ResourceLimit
                              ? CommanderResultCode::ExecutionFailed
                              : CommanderResultCode::InvalidRequest;
        return terminalFailure( code, reasonFor( result ),
                                tr( "%1 was refused: %2." ).arg( action, reasonFor( result ) ),
                                stateNow() );
    };
    const auto requireEpoch = [ & ]() -> std::optional<CommanderResult> {
        if ( fields.endpointId.isEmpty() || !fields.connectionGeneration )
            return terminalFailure( CommanderResultCode::InvalidRequest,
                                    QStringLiteral( "invalid_request" ),
                                    tr( "%1 needs endpoint_id and connection_generation from "
                                        "get_terminal_state." )
                                        .arg( action ),
                                    stateNow() );
        const auto epoch = session->terminalEpoch();
        if ( !session->isConnectionOpen() || fields.endpointId != epoch.endpointId
             || *fields.connectionGeneration != epoch.generation )
            return refused( { terminal::Status::StaleGeneration, 0, {} } );
        return std::nullopt;
    };
    const terminal::Epoch requested{ fields.endpointId, fields.connectionGeneration.value_or( 0 ) };

    switch ( request.action ) {
    case CommanderAction::GetTerminalState:
        return commanderSuccess( {}, stateNow() );

    case CommanderAction::SetTerminalMode: {
        if ( fields.mode != QStringLiteral( "log" ) && fields.mode != QStringLiteral( "inspect" ) )
            return terminalFailure(
                CommanderResultCode::InvalidRequest, QStringLiteral( "unsupported_mode" ),
                tr( "set_terminal_mode accepts mode log or inspect; typing modes are not "
                    "available." ),
                stateNow() );
        // The user can always go back to the log, also after the connection closed (the
        // identity and the permission end with it). Automation keeps the full checks: it must not
        // drop the user's view or revoke the user's grant blindly.
        if ( fields.mode == QStringLiteral( "log" ) && !automated ) {
            session->detachTerminal();
            updateTerminalPresentation( crawler );
            return commanderSuccess( {}, stateNow() );
        }
        if ( auto failure = requireEpoch() )
            return *failure;
        if ( automated && !session->terminalStatus().automationPermitted )
            return refused(
                { terminal::Status::InvalidRequest, 0, QStringLiteral( "permission_denied" ) } );
        if ( fields.mode == QStringLiteral( "log" ) ) {
            session->detachTerminal();
        }
        else {
            const auto attached = session->attachTerminal();
            if ( attached.status != terminal::Status::Ok )
                return refused( attached );
        }
        updateTerminalPresentation( crawler );
        return commanderSuccess( {}, stateNow() );
    }

    case CommanderAction::ResizeTerminal: {
        if ( !fields.columns || !fields.rows )
            return terminalFailure( CommanderResultCode::InvalidRequest,
                                    QStringLiteral( "invalid_request" ),
                                    tr( "resize_terminal needs columns and rows." ), stateNow() );
        if ( auto failure = requireEpoch() )
            return *failure;
        const auto resized
            = session->resizeTerminal( requested, { *fields.columns, *fields.rows }, automated );
        if ( resized.status != terminal::Status::Ok )
            return refused( resized );
        return commanderSuccess( {}, stateNow() );
    }

    case CommanderAction::SetTerminalAutomationPermission: {
        if ( !request.enabled )
            return terminalFailure( CommanderResultCode::InvalidRequest,
                                    QStringLiteral( "invalid_request" ),
                                    tr( "set_terminal_automation_permission needs enabled or "
                                        "disabled." ),
                                    stateNow() );
        if ( auto failure = requireEpoch() )
            return *failure;
        const auto changed
            = session->setTerminalAutomationPermission( requested, *request.enabled );
        if ( changed.status != terminal::Status::Ok )
            return refused( changed );
        // Also in log mode, where no terminal view listens for the change.
        updateTerminalPresentation( crawler );
        return commanderSuccess( {}, stateNow() );
    }

    case CommanderAction::GetTerminalScreen: {
        const auto status = session->terminalStatus();
        if ( !status.attachment )
            return refused(
                { terminal::Status::InvalidRequest, 0, QStringLiteral( "not_attached" ) } );
        const auto& attachment = *status.attachment;
        const int first = fields.firstCell.value_or( 0 );
        const int count = fields.cellCount.value_or( DefaultPageCells );
        if ( count < 1 || count > MaxPageCells )
            return refused(
                { terminal::Status::InvalidRequest, 0, QStringLiteral( "page_limit" ) } );
        // A continuation names the page it continues: attachment, generation and revision.
        const bool continuation = first > 0 || fields.revision || !fields.attachmentId.isEmpty();
        if ( continuation ) {
            if ( fields.attachmentId.isEmpty() || !fields.connectionGeneration || !fields.revision
                 || *fields.revision == 0 )
                return refused(
                    { terminal::Status::InvalidRequest, 0, QStringLiteral( "invalid_request" ) } );
            if ( fields.attachmentId != attachment.attachmentId
                 || *fields.connectionGeneration != attachment.epoch.generation )
                return refused( { terminal::Status::StaleGeneration, 0, {} } );
        }
        const auto page = session->terminalScreen( first, count, fields.revision.value_or( 0 ),
                                                   fields.attachmentId );
        const bool incomplete
            = page.result.status == terminal::Status::ResourceLimit && !page.cells.isEmpty();
        if ( page.result.status != terminal::Status::Ok && !incomplete )
            return refused( page.result );
        QVariantList cells;
        cells.reserve( page.cells.size() );
        for ( const auto& cell : page.cells )
            cells.append( cellPayload( cell ) );
        QVariantMap payload{ { QStringLiteral( "attachmentId" ), attachment.attachmentId },
                             { QStringLiteral( "connectionGeneration" ),
                               QString::number( attachment.epoch.generation ) },
                             { QStringLiteral( "revision" ), QString::number( page.revision ) },
                             { QStringLiteral( "columns" ), page.size.columns },
                             { QStringLiteral( "rows" ), page.size.rows },
                             { QStringLiteral( "firstCell" ), page.firstCell },
                             { QStringLiteral( "nextCell" ), page.nextCell },
                             { QStringLiteral( "cursorRow" ), page.cursorRow },
                             { QStringLiteral( "cursorColumn" ), page.cursorColumn },
                             { QStringLiteral( "cursorVisible" ), page.cursorVisible },
                             { QStringLiteral( "alternateScreen" ), page.alternateScreen },
                             // A frozen incomplete screen is still readable, and says so.
                             { QStringLiteral( "complete" ), !incomplete },
                             { QStringLiteral( "reason" ),
                               incomplete ? page.result.reason : QString() },
                             { QStringLiteral( "cells" ), cells } };
        const auto encoded = QJsonDocument( QJsonObject::fromVariantMap( payload ) )
                                 .toJson( QJsonDocument::Compact )
                                 .size();
        if ( encoded > MaxPageBytes )
            return refused(
                { terminal::Status::ResourceLimit, 0, QStringLiteral( "page_byte_limit" ) } );
        return commanderSuccess( {}, payload );
    }

    default:
        return terminalFailure( CommanderResultCode::InvalidRequest,
                                QStringLiteral( "invalid_request" ),
                                tr( "Not a terminal action." ) );
    }
}

CommanderResult MainWindow::runTerminalGuiRequest( CrawlerWidget* crawler,
                                                   CommanderRequest request )
{
    // GUI controls use the same Commander route as automation; only this dispatcher sets the gui
    // origin, never a caller-serialized field.
    request.origin = CommanderOriginGui;
    auto* session = streamSessionForCrawler( crawler );
    if ( session != nullptr ) {
        request.tabId = actionsTabIdForSession( session );
    }
    return commanderTerminal( request );
}

void MainWindow::createTerminalActions()
{
    terminalInspectAction_ = new QAction( QIcon( ":/images/tool-terminal-inspect.svg" ),
                                          tr( "Terminal inspection" ), this );
    terminalInspectAction_->setObjectName( QStringLiteral( "terminalPresentationSelector" ) );
    terminalInspectAction_->setCheckable( true );
    terminalInspectAction_->setToolTip(
        tr( "Show this serial session as a read-only terminal screen instead of its log. "
            "Nothing you type is sent and replies to the device are suppressed." ) );
    terminalInspectAction_->setStatusTip( terminalInspectAction_->toolTip() );
    connect( terminalInspectAction_, &QAction::triggered, this, [ this ]( bool checked ) {
        auto* crawler = currentCrawlerWidget();
        auto* session = streamSessionForCrawler( crawler );
        if ( session == nullptr ) {
            updateTerminalActions();
            return;
        }
        CommanderRequest request;
        request.action = CommanderAction::SetTerminalMode;
        request.terminal.mode = checked ? QStringLiteral( "inspect" ) : QStringLiteral( "log" );
        request.terminal.endpointId = session->terminalEpoch().endpointId;
        request.terminal.connectionGeneration = session->terminalEpoch().generation;
        const auto result = runTerminalGuiRequest( crawler, request );
        if ( !result.ok() ) {
            statusBar()->showMessage( result.message, 5000 );
        }
        updateTerminalPresentation( crawler );
    } );

    terminalAutomationAction_
        = new QAction( tr( "Allow automation to control terminal display" ), this );
    terminalAutomationAction_->setObjectName( QStringLiteral( "terminalAutomationPermission" ) );
    terminalAutomationAction_->setCheckable( true );
    terminalAutomationAction_->setToolTip(
        tr( "Let CLI, MCP and Python requests switch or resize the terminal display of this "
            "session until its connection ends. It never allows typing, sending or process "
            "control and is never saved." ) );
    terminalAutomationAction_->setStatusTip( terminalAutomationAction_->toolTip() );
    connect( terminalAutomationAction_, &QAction::triggered, this, [ this ]( bool checked ) {
        auto* crawler = currentCrawlerWidget();
        auto* session = streamSessionForCrawler( crawler );
        if ( session == nullptr ) {
            updateTerminalActions();
            return;
        }
        CommanderRequest request;
        request.action = CommanderAction::SetTerminalAutomationPermission;
        request.enabled = checked;
        request.terminal.endpointId = session->terminalEpoch().endpointId;
        request.terminal.connectionGeneration = session->terminalEpoch().generation;
        const auto result = runTerminalGuiRequest( crawler, request );
        if ( !result.ok() ) {
            statusBar()->showMessage( result.message, 5000 );
        }
        updateTerminalActions();
    } );

    // UT03a. Both are GUI decisions: this dispatcher is the only caller that is not automated.
    terminalInputAction_ = new QAction( QIcon( ":/images/tool-terminal-type.svg" ),
                                        tr( "Type into device" ), this );
    terminalInputAction_->setObjectName( QStringLiteral( "terminalInputArmed" ) );
    // Automation arms input only through set_terminal_input, under the user's permission.
    terminalInputAction_->setProperty( kUiUserOnlyProperty, true );
    terminalInputAction_->setCheckable( true );
    terminalInputAction_->setToolTip(
        tr( "Send what you type in the terminal screen to the device. While typing is on, "
            "Actions, response steps and scripts cannot write to this port. Typed bytes are not "
            "written to the capture file; the device may still echo them." ) );
    terminalInputAction_->setStatusTip( terminalInputAction_->toolTip() );
    connect( terminalInputAction_, &QAction::triggered, this, [ this ]( bool checked ) {
        auto* session = streamSessionForCrawler( currentCrawlerWidget() );
        if ( session != nullptr ) {
            const auto result
                = session->setTerminalInput( session->terminalEpoch(), checked, false );
            // The session may be gone now: only the result is used.
            if ( result.status != terminal::Status::Ok ) {
                statusBar()->showMessage(
                    tr( "Type into device was refused: %1." ).arg( reasonFor( result ) ), 5000 );
            }
        }
        updateTerminalActions();
    } );

    terminalInputPermissionAction_ = new QAction( tr( "Allow automation to type" ), this );
    terminalInputPermissionAction_->setObjectName( QStringLiteral( "terminalInputPermission" ) );
    // Automation can never grant itself the right to type.
    terminalInputPermissionAction_->setProperty( kUiUserOnlyProperty, true );
    terminalInputPermissionAction_->setCheckable( true );
    terminalInputPermissionAction_->setToolTip(
        tr( "Let CLI, MCP and Python requests (scripts run from CILogg included) arm input and "
            "type into this session's device until the terminal is closed or the connection "
            "ends. It is never saved." ) );
    terminalInputPermissionAction_->setStatusTip( terminalInputPermissionAction_->toolTip() );
    connect( terminalInputPermissionAction_, &QAction::triggered, this, [ this ]( bool checked ) {
        auto* session = streamSessionForCrawler( currentCrawlerWidget() );
        if ( session != nullptr ) {
            const auto result
                = session->setTerminalInputPermission( session->terminalEpoch(), checked );
            if ( result.status != terminal::Status::Ok ) {
                statusBar()->showMessage( tr( "Allow automation to type was refused: %1." )
                                              .arg( reasonFor( result ) ),
                                          5000 );
            }
        }
        updateTerminalActions();
    } );
    updateTerminalActions();
}

namespace {
// UT03a: typed input from the GUI viewport (never automated). Task 3 moves this onto the shared
// Commander operations.
CommanderResult terminalGuiInput( StreamSession* target, const QString& tabId,
                                  const TerminalScreenView::Input& input )
{
    const auto tr = []( const char* text ) {
        return QCoreApplication::translate( "MainWindow", text );
    };
    QPointer<StreamSession> session( target );
    if ( session.isNull() ) {
        return terminalFailure( CommanderResultCode::NotFound, QStringLiteral( "not_found" ),
                                tr( "The terminal's session has ended." ) );
    }
    // Bound to the connection the view shows: a reconnect makes it stale, never redirected.
    const terminal::Epoch epoch{ input.endpointId, input.connectionGeneration };
    terminal::Result result;
    switch ( input.kind ) {
    case TerminalScreenView::Input::Kind::Key:
        result = session->sendTerminalKey( epoch, input.key, input.shift, input.control,
                                           input.alt, false );
        break;
    case TerminalScreenView::Input::Kind::Paste:
        result = session->pasteTerminalText( epoch, input.text, input.confirmMultiline, false );
        break;
    case TerminalScreenView::Input::Kind::Text:
        result = session->sendTerminalText( epoch, input.text, false );
        break;
    }
    if ( result.status == terminal::Status::Ok ) {
        return commanderSuccess( {}, {} );
    }
    // Ids, lengths and decisions only: typed text never reaches a log or a message.
    LOG_DEBUG << "Terminal input refused: reason=" << reasonFor( result )
              << " bytes=" << input.text.size();
    const auto code = result.status == terminal::Status::ResourceLimit
                          ? CommanderResultCode::ExecutionFailed
                          : CommanderResultCode::InvalidRequest;
    // Sending drives the writer, whose observers may have closed the session meanwhile.
    return terminalFailure( code, reasonFor( result ),
                            tr( "Typing was refused: %1." ).arg( reasonFor( result ) ),
                            session ? statePayload( *session, tabId ) : QVariantMap{} );
}
} // namespace

void MainWindow::updateTerminalActions()
{
    if ( terminalInspectAction_ == nullptr ) {
        return;
    }
    auto* crawler = currentCrawlerWidget();
    auto* session = streamSessionForCrawler( crawler );
    if ( session == nullptr ) {
        terminalInspectAction_->setEnabled( false );
        terminalInspectAction_->setChecked( false );
        terminalAutomationAction_->setEnabled( false );
        terminalAutomationAction_->setChecked( false );
        terminalInputAction_->setEnabled( false );
        terminalInputAction_->setChecked( false );
        terminalInputPermissionAction_->setEnabled( false );
        terminalInputPermissionAction_->setChecked( false );
        // The tab lost its session: nothing could switch back, so the log returns.
        if ( crawler != nullptr && crawler->terminalView() != nullptr ) {
            crawler->setTerminalView( nullptr );
        }
        return;
    }
    const auto status = session->terminalStatus();
    terminalInspectAction_->setEnabled( session->isConnectionOpen() || status.requested );
    terminalInspectAction_->setChecked( status.requested );
    terminalAutomationAction_->setEnabled( session->isConnectionOpen() );
    terminalAutomationAction_->setChecked( status.automationPermitted );
    // Typing needs the screen attached to the open connection.
    const auto lifecycle = status.attachment ? status.attachment->lifecycle
                                             : terminal::Lifecycle::Detached;
    const bool attached = session->isConnectionOpen()
                          && ( lifecycle == terminal::Lifecycle::Attaching
                               || lifecycle == terminal::Lifecycle::Attached );
    terminalInputAction_->setEnabled( attached );
    terminalInputAction_->setChecked( status.inputState
                                          == StreamSession::TerminalInputState::Arming
                                      || status.inputState
                                             == StreamSession::TerminalInputState::Armed );
    terminalInputPermissionAction_->setEnabled( attached );
    terminalInputPermissionAction_->setChecked( status.inputPermitted );
    // A presentation changed by automation (or a reattach after a reconnect) needs its view.
    const bool wanted = status.requested || status.attachment.has_value();
    if ( crawler != nullptr && wanted != ( crawler->terminalView() != nullptr ) ) {
        updateTerminalPresentation( crawler );
    }
}

void MainWindow::updateTerminalPresentation( CrawlerWidget* crawler )
{
    if ( crawler == nullptr ) {
        return;
    }
    auto* session = streamSessionForCrawler( crawler );
    const auto status
        = session != nullptr ? session->terminalStatus() : StreamSession::TerminalStatus{};
    const bool show = status.requested || status.attachment.has_value();
    if ( !show ) {
        crawler->setTerminalView( nullptr );
    }
    else if ( crawler->terminalView() == nullptr ) {
        QPointer<CrawlerWidget> owner( crawler );
        auto* view = new TerminalScreenView( [ this, owner ]( CommanderRequest request ) {
            return owner ? runTerminalGuiRequest( owner, std::move( request ) )
                         : terminalFailure( CommanderResultCode::NotFound,
                                            QStringLiteral( "not_found" ), tr( "Tab closed." ) );
        } );
        view->setInputSender( [ this, owner ]( const TerminalScreenView::Input& input ) {
            auto* current = owner ? streamSessionForCrawler( owner ) : nullptr;
            if ( current == nullptr ) {
                return terminalFailure( CommanderResultCode::NotFound,
                                        QStringLiteral( "not_found" ), tr( "Tab closed." ) );
            }
            return terminalGuiInput( current, actionsTabIdForSession( current ), input );
        } );
        view->setInputAction( terminalInputAction_ );
        view->setEndpointName( session->captureSettings().portName );
        // Bound to the view: the connection ends when the view or the session goes.
        connect( session, &StreamSession::terminalChanged, view, [ this, view ] {
            view->refresh();
            updateTerminalActions();
        } );
        crawler->setTerminalView( view );
    }
    else if ( auto* view = qobject_cast<TerminalScreenView*>( crawler->terminalView() ) ) {
        view->refresh();
    }
    if ( crawler == currentCrawlerWidget() ) {
        // Both controls follow every change, also those made by automation in log mode.
        updateTerminalActions();
    }
}

void MainWindow::updateTerminalPresentationsForPath( const QString& filePath )
{
    for ( int index = 0; index < paneArea_->count(); ++index ) {
        auto* crawler = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );
        if ( crawler != nullptr && session_.getFilename( crawler ) == filePath ) {
            updateTerminalPresentation( crawler );
        }
    }
    updateTerminalActions();
}

#endif
