#include "updateuicontroller.h"

#include <QAbstractButton>
#include <QDesktopServices>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>

#include "githubaccount.h"
#include "githubsigninui.h"
#include "log.h"
#include "updatedialog.h"

UpdateUiController::UpdateUiController( VersionChecker& checker, ParentProvider parentProvider,
                                        ActionProvider actionProvider, QString context,
                                        QObject* parent )
    : QObject( parent )
    , checker_( checker )
    , parentProvider_( std::move( parentProvider ) )
    , actionProvider_( std::move( actionProvider ) )
    , context_( std::move( context ) )
{
    connect( &checker_, &VersionChecker::releaseFound, this, &UpdateUiController::presentRelease );
    connect( &checker_, &VersionChecker::downloadProgress, this,
             &UpdateUiController::updateProgress );
    connect( &checker_, &VersionChecker::updateReady, this, &UpdateUiController::updateReady );
    // Only user-initiated operations report errorOccurred; background check failures are
    // logged by the checker and retried without a dialog.
    connect( &checker_, &VersionChecker::errorOccurred, this, &UpdateUiController::updateFailed );
    connect( &checker_, &VersionChecker::installFailed, this, &UpdateUiController::installFailed );
    LOG_INFO << "Update UI controller attached; context=" << context_;
}

QWidget* UpdateUiController::parentWidget() const
{
    auto* widget = parentProvider_ ? parentProvider_() : nullptr;
    LOG_DEBUG << "Update UI parent decision; context=" << context_
              << ", available=" << ( widget != nullptr );
    return widget;
}

void UpdateUiController::presentRelease( const ReleaseInfo& release )
{
    const auto action = actionProvider_ ? actionProvider_() : UpdateAction::Notify;
    LOG_INFO << "Presenting update dialog; context=" << context_ << ", tag=" << release.tag
             << ", action=" << static_cast<int>( action )
             << ", installable=" << release.canAutomaticallyUpdate();
    UpdateDialog dialog( release, action, parentWidget() );
    dialog.exec();
    if ( dialog.choice() == UpdateDialog::Choice::OpenRelease ) {
        const bool opened = QDesktopServices::openUrl( release.pageUrl );
        LOG_INFO << "Update dialog decision; context=" << context_
                 << ", choice=open-release, result=" << opened;
        return;
    }
    if ( dialog.choice() == UpdateDialog::Choice::Later ) {
        LOG_INFO << "Update dialog decision; context=" << context_ << ", choice=later";
        return;
    }

    const bool installOnExit = dialog.choice() == UpdateDialog::Choice::DownloadAndInstall;
    LOG_INFO << "Update dialog decision; context=" << context_
             << ", choice=download, install-on-exit=" << installOnExit;
    closeProgress();
    progress_ = new QProgressDialog( tr( "Downloading and verifying CILogg update…" ),
                                     tr( "Cancel" ), 0, 100, parentWidget() );
    progress_->setWindowModality( Qt::WindowModal );
    progress_->setAutoClose( false );
    connect( progress_, &QProgressDialog::canceled, &checker_, &VersionChecker::cancelDownload );
    progress_->show();
    checker_.downloadUpdate( release, installOnExit );
}

void UpdateUiController::updateProgress( qint64 received, qint64 total )
{
    if ( !progress_ ) {
        LOG_DEBUG << "Update progress ignored because no dialog is active; context=" << context_;
        return;
    }
    if ( total <= 0 ) {
        LOG_DEBUG << "Update progress remains indeterminate; context=" << context_
                  << ", received=" << received << ", total=" << total;
        return;
    }
    const auto percent = static_cast<int>( received * 100 / total );
    progress_->setValue( percent );
    LOG_DEBUG << "Update progress; context=" << context_ << ", received=" << received
              << ", total=" << total << ", percent=" << percent;
}

void UpdateUiController::updateReady( const PendingUpdate& pending )
{
    closeProgress();
    LOG_INFO << "Verified update ready; context=" << context_
             << ", install-on-exit=" << pending.installOnExit
             << ", package=" << pending.packagePath;
    QMessageBox::information(
        parentWidget(), tr( "CILogg Update" ),
        pending.installOnExit
            ? tr( "The verified update is staged and will be installed after CILogg exits "
                  "cleanly." )
            : tr( "The verified update package is ready at:\n%1" ).arg( pending.packagePath ) );
}

void UpdateUiController::updateFailed( const QString& message )
{
    closeProgress();
    LOG_WARNING << "Update UI reports failure; context=" << context_ << ", message=" << message;
    // #339: GitHub's anonymous limit is 60 requests an hour; a signed-in check gets 5000.
    if ( checker_.lastFailureWasRateLimit() ) {
        auto& account = cilogg::github::GitHubAccount::shared();
        using State = cilogg::github::GitHubAccount::State;
        if ( account.canSignIn() && account.state() != State::SignedIn ) {
            QMessageBox box( QMessageBox::Warning, tr( "CILogg Update" ), message,
                             QMessageBox::NoButton, parentWidget() );
            box.setInformativeText(
                tr( "GitHub limits update checks without a sign-in to 60 requests an hour. "
                    "Sign in with GitHub to raise the limit to 5000." ) );
            auto* signIn = box.addButton( tr( "Sign in with GitHub" ), QMessageBox::AcceptRole );
            box.addButton( QMessageBox::Close );
            box.exec();
            if ( box.clickedButton() == signIn ) {
                LOG_INFO << "Rate-limited update check: sign-in chosen; context=" << context_;
                cilogg::githubui::startSignIn( parentWidget(), account );
            }
            return;
        }
    }
    QMessageBox::warning( parentWidget(), tr( "CILogg Update" ), message );
}

void UpdateUiController::installFailed( const QString& message )
{
    LOG_WARNING << "Update UI reports a failed exit-time install; context=" << context_;
    QMessageBox box( QMessageBox::Warning, tr( "CILogg Update" ), message, QMessageBox::NoButton,
                     parentWidget() );
    // The verified package stays ready after a failed install; it can be scheduled again.
    const bool retryable = checker_.state() == UpdateState::Ready;
    QAbstractButton* retryNow = nullptr;
    QAbstractButton* retryOnExit = nullptr;
    if ( retryable ) {
        if ( exitHandler_ )
            retryNow = box.addButton( tr( "Retry Now" ), QMessageBox::AcceptRole );
        retryOnExit = box.addButton( tr( "Retry on Exit" ), QMessageBox::ActionRole );
        box.setInformativeText(
            exitHandler_ ? tr( "Retry Now exits CILogg, installs the update and starts CILogg "
                               "again. Retry on Exit installs it the next time CILogg exits." )
                         : tr( "Retry on Exit installs the update the next time CILogg exits." ) );
    }
    box.addButton( QMessageBox::Close );
    box.exec();
    const auto* clicked = box.clickedButton();
    if ( clicked == nullptr || ( clicked != retryNow && clicked != retryOnExit ) ) {
        LOG_INFO << "Failed exit-time install acknowledged; context=" << context_;
        return;
    }
    QString error;
    if ( !checker_.scheduleReadyUpdate( &error ) ) {
        QMessageBox::warning( parentWidget(), tr( "CILogg Update" ), error );
        return;
    }
    const bool now = clicked == retryNow;
    LOG_INFO << "Failed exit-time install scheduled again; context=" << context_
             << ", exit-now=" << now;
    if ( now )
        exitHandler_();
}

void UpdateUiController::closeProgress()
{
    if ( !progress_ ) {
        LOG_DEBUG << "Update progress close skipped; context=" << context_ << ", active=false";
        return;
    }
    LOG_DEBUG << "Closing update progress dialog; context=" << context_;
    progress_->close();
    progress_->deleteLater();
    progress_.clear();
}
