#pragma once

#include <QGroupBox>
#include <QPointer>

class QLabel;
class QPushButton;
class QWidget;

namespace cilogg::github {
class GitHubAccount;
}

// The Sign in with GitHub user interface (issue #339).
namespace cilogg::githubui {

// Opens GitHub's sign-in page in the web browser and shows a "Waiting for GitHub" dialog with a
// Cancel button until the sign-in finishes, fails, times out or is cancelled. Returns at once;
// the account's signInFinished() reports the result. False when the sign-in could not start.
bool startSignIn( QWidget* parent, github::GitHubAccount& account );

// Settings > Updates: "Signed in as <login>", Sign in with GitHub and Sign out. A build without the
// OAuth App's secret shows only the state and the Sign out button for an older sign-in.
class AccountBox final : public QGroupBox {
    Q_OBJECT

public:
    explicit AccountBox( github::GitHubAccount& account, QWidget* parent = nullptr );

private:
    void refresh();

    QPointer<github::GitHubAccount> account_;
    QLabel* status_ = nullptr;
    QPushButton* signIn_ = nullptr;
    QPushButton* signOut_ = nullptr;
};

} // namespace cilogg::githubui
