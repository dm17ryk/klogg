#include "githubsigninui.h"

#include <QDesktopServices>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QVBoxLayout>
#include <memory>
#include <utility>

#include "githubaccount.h"
#include "log.h"

namespace cilogg::githubui {
namespace {
// The one "Waiting for GitHub" dialog; a second request raises it.
QPointer<QProgressDialog>& waitingDialog()
{
    static QPointer<QProgressDialog> dialog;
    return dialog;
}

// The result, without a nested event loop: signInFinished() can come from inside a sign-out
// (Commander, CLI) or a network handler, which must not wait for the user to close a message.
void showResult( QWidget* owner, bool succeeded, const QString& message )
{
    auto* box = new QMessageBox( succeeded ? QMessageBox::Information : QMessageBox::Warning,
                                 QObject::tr( "Sign in with GitHub" ), message, QMessageBox::Ok,
                                 owner );
    box->setAttribute( Qt::WA_DeleteOnClose );
    box->open();
}
} // namespace

bool startSignIn( QWidget* parent, github::GitHubAccount& account )
{
    if ( auto& existing = waitingDialog(); existing && account.isSigningIn() ) {
        existing->raise();
        existing->activateWindow();
        return true;
    }
    if ( !account.startSignIn( []( const QUrl& url ) { return QDesktopServices::openUrl( url ); } ) ) {
        LOG_INFO << "GitHub sign-in did not start; available=" << account.canSignIn();
        return false;
    }

    auto* dialog = new QProgressDialog(
        QObject::tr( "Sign in to GitHub in the web browser that just opened, then return to "
                     "CILogg." ),
        QObject::tr( "Cancel" ), 0, 0, parent );
    dialog->setWindowTitle( QObject::tr( "Sign in with GitHub" ) );
    dialog->setWindowModality( Qt::WindowModal );
    dialog->setMinimumDuration( 0 );
    dialog->setAutoClose( false );
    dialog->setAutoReset( false );
    dialog->setAttribute( Qt::WA_DeleteOnClose );
    waitingDialog() = dialog;

    // Cancel (here, or a sign-out from anywhere) stops the sign-in; its signInFinished() then
    // closes the dialog without a message.
    auto cancelled = std::make_shared<bool>( false );
    auto reported = std::make_shared<bool>( false );
    QPointer<github::GitHubAccount> guardedAccount( &account );
    // Closing the dialog emits canceled() too: once the result is in, that is not a Cancel.
    QObject::connect( dialog, &QProgressDialog::canceled, dialog,
                      [ guardedAccount, cancelled, reported ] {
        if ( *reported ) {
            return;
        }
        *cancelled = true;
        if ( guardedAccount ) {
            guardedAccount->cancelSignIn();
        }
    } );
    // The dialog gone before the result (its window closed) takes its attempt with it: only one
    // attempt runs at a time, and it is still this one while nothing was reported.
    QObject::connect( dialog, &QObject::destroyed, &account, [ guardedAccount, reported ] {
        if ( std::exchange( *reported, true ) ) {
            return;
        }
        if ( guardedAccount ) {
            guardedAccount->cancelSignIn();
        }
    } );
    QObject::connect( &account, &github::GitHubAccount::signInFinished, dialog,
                      [ dialog, cancelled, reported ]( bool succeeded, const QString& message,
                                                       bool wasCancelled ) {
                          if ( std::exchange( *reported, true ) ) {
                              return;
                          }
                          QPointer<QWidget> owner = dialog->parentWidget();
                          dialog->close();
                          if ( *cancelled || wasCancelled ) {
                              return;
                          }
                          showResult( owner, succeeded, message );
                      } );
    dialog->show();
    return true;
}

AccountBox::AccountBox( github::GitHubAccount& account, QWidget* parent )
    : QGroupBox( tr( "GitHub account" ), parent )
    , account_( &account )
    , status_( new QLabel( this ) )
    , signIn_( new QPushButton( tr( "Sign in with GitHub" ), this ) )
    , signOut_( new QPushButton( tr( "Sign out" ), this ) )
{
    status_->setWordWrap( true );
    status_->setTextInteractionFlags( Qt::TextSelectableByMouse );
    auto* hint = new QLabel(
        tr( "Signing in raises GitHub's limit for update checks and GitHub plugin repositories "
            "from 60 to 5000 requests per hour, and lets CILogg read private plugin "
            "repositories you can access. A repository's own token is used before the "
            "sign-in." ),
        this );
    hint->setWordWrap( true );

    auto* buttons = new QHBoxLayout;
    buttons->addWidget( signIn_ );
    buttons->addWidget( signOut_ );
    buttons->addStretch();
    auto* layout = new QVBoxLayout( this );
    layout->addWidget( status_ );
    layout->addWidget( hint );
    layout->addLayout( buttons );

    connect( signIn_, &QPushButton::clicked, this, [ this ] {
        if ( account_ ) {
            startSignIn( window(), *account_ );
        }
    } );
    connect( signOut_, &QPushButton::clicked, this, [ this ] {
        if ( !account_ ) {
            return;
        }
        QPointer<AccountBox> self( this );
        account_->signOut( [ self ]( const QString& error ) {
            if ( self && !error.isEmpty() ) {
                QMessageBox::warning( self->window(), tr( "GitHub account" ),
                                      tr( "The sign-in could not be removed from the "
                                          "credential store: %1" )
                                          .arg( error ) );
            }
        } );
    } );
    connect( &account, &github::GitHubAccount::changed, this, &AccountBox::refresh );
    refresh();
}

void AccountBox::refresh()
{
    if ( !account_ ) {
        setVisible( false );
        return;
    }
    using State = github::GitHubAccount::State;
    const auto state = account_->state();
    const bool hasSignIn = state == State::SignedIn || state == State::Expired;
    // A build without the OAuth App's secret keeps the personal access token path only; it still
    // shows an older sign-in so it can be signed out.
    setVisible( account_->canSignIn() || hasSignIn );
    status_->setText( account_->statusText() );
    signIn_->setVisible( account_->canSignIn() && state != State::SignedIn );
    signIn_->setEnabled( state != State::Loading && !account_->isSigningIn() );
    signIn_->setText( state == State::Expired ? tr( "Sign in again" ) : tr( "Sign in with GitHub" ) );
    signOut_->setVisible( hasSignIn );
}

} // namespace cilogg::githubui
