#include <catch2/catch.hpp>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalSpy>
#include <QStandardItemModel>
#include <QTableView>
#include <QTest>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "uiautomation.h"
#include "actionsresponseswindow.h"

TEST_CASE( "UI commands inspect and edit dialogs through the normal Qt signals", "[ui][commander]" )
{
    QWidget owner;
    QDialog dialog( &owner );
    auto* layout = new QVBoxLayout( &dialog );
    auto* field = new QLineEdit( &dialog );
    field->setObjectName( "testField" );
    auto* check = new QCheckBox( &dialog );
    check->setObjectName( "testCheck" );
    auto* button = new QPushButton( &dialog );
    button->setObjectName( "testButton" );
    layout->addWidget( field );
    layout->addWidget( check );
    layout->addWidget( button );
    dialog.show();
    QSignalSpy edits( field, &QLineEdit::textChanged );
    QSignalSpy clicks( button, &QPushButton::clicked );

    CommanderRequest request;
    request.action = CommanderAction::GetUi;
    const auto objects = executeUiAutomation( &owner, request ).payload.value( "objects" ).toList();
    REQUIRE( !objects.isEmpty() );

    request.action = CommanderAction::SetUi;
    request.objectName = "testField";
    request.definitionPayload = { { "text", "Changed by CLI" } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    REQUIRE( field->text() == "Changed by CLI" );
    REQUIRE( edits.count() == 1 );

    request.action = CommanderAction::ActivateUi;
    request.searchText = "Ctrl+A";
    request.definitionPayload.clear();
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    QTest::qWait( 10 );
    REQUIRE( field->selectedText() == field->text() );
    request.searchText.clear();
    request.action = CommanderAction::SetUi;

    request.definitionPayload = { { "text", "Do not apply" }, { "unsupported", 1 } };
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::InvalidRequest );
    REQUIRE( field->text() == "Changed by CLI" );
    field->setReadOnly( true );
    request.definitionPayload = { { "text", "read-only" } };
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::InvalidRequest );
    REQUIRE( field->text() == "Changed by CLI" );

    request.objectName = "testCheck";
    request.definitionPayload = { { "checked", true } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    REQUIRE( check->isChecked() );

    request.action = CommanderAction::ActivateUi;
    request.objectName = "testButton";
    request.definitionPayload.clear();
    REQUIRE( executeUiAutomation( &owner, request ).payload.value( "queued" ).toBool() );
    REQUIRE( clicks.count() == 0 );
    QTest::qWait( 10 );
    REQUIRE( clicks.count() == 1 );

    button->setEnabled( false );
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::ExecutionFailed );
    request.objectName = "does-not-exist";
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::NotFound );
}

TEST_CASE( "UI commands refuse user-only controls and their contents", "[ui][commander][UT03a]" )
{
    QWidget owner;
    auto* layout = new QVBoxLayout( &owner );
    auto* guarded = new QWidget( &owner );
    guarded->setObjectName( "userOnlyPanel" );
    guarded->setProperty( kUiUserOnlyProperty, true );
    auto* guardedLayout = new QVBoxLayout( guarded );
    auto* inner = new QPushButton( guarded );
    inner->setObjectName( "userOnlyInner" );
    guardedLayout->addWidget( inner );
    auto* field = new QLineEdit( &owner );
    field->setObjectName( "proxiedField" );
    field->setFocusProxy( guarded );
    auto* grant = new QAction( &owner );
    grant->setObjectName( "userOnlyGrant" );
    grant->setCheckable( true );
    grant->setProperty( kUiUserOnlyProperty, true );
    owner.addAction( grant );
    layout->addWidget( guarded );
    layout->addWidget( field );
    owner.show();
    QSignalSpy clicks( inner, &QPushButton::clicked );
    QSignalSpy grants( grant, &QAction::triggered );

    CommanderRequest request;
    request.action = CommanderAction::ActivateUi;
    for ( const auto* name : { "userOnlyPanel", "userOnlyInner", "userOnlyGrant" } ) {
        request.objectName = name;
        CHECK( executeUiAutomation( &owner, request ).code
               == CommanderResultCode::ExecutionFailed );
    }
    // Keys sent to a control that hands its focus to a user-only one are refused as well.
    request.objectName = "proxiedField";
    request.searchText = "Return";
    CHECK( executeUiAutomation( &owner, request ).code == CommanderResultCode::ExecutionFailed );
    request.searchText.clear();
    request.objectName = "userOnlyInner";
    request.definitionPayload = { { "event", "click" } };
    CHECK( executeUiAutomation( &owner, request ).code == CommanderResultCode::ExecutionFailed );
    request.action = CommanderAction::SetUi;
    request.objectName = "userOnlyGrant";
    request.definitionPayload = { { "checked", true } };
    CHECK( executeUiAutomation( &owner, request ).code == CommanderResultCode::ExecutionFailed );
    // Inspection stays available.
    request.action = CommanderAction::GetUi;
    request.definitionPayload.clear();
    CHECK( executeUiAutomation( &owner, request ).ok() );
    QTest::qWait( 10 );
    CHECK( clicks.count() == 0 );
    CHECK( grants.count() == 0 );
    CHECK_FALSE( grant->isChecked() );
}

TEST_CASE( "UI commands refuse user-only actions shown in menus and tool bars",
           "[ui][commander][UT03a]" )
{
    QWidget owner;
    auto* layout = new QVBoxLayout( &owner );
    auto* grant = new QAction( "Grant", &owner );
    grant->setObjectName( "userOnlyGrant" );
    grant->setProperty( kUiUserOnlyProperty, true );
    auto* plain = new QAction( "Plain", &owner );
    plain->setObjectName( "plainAction" );
    auto* toolBar = new QToolBar( &owner );
    toolBar->setObjectName( "testToolBar" );
    toolBar->addAction( grant );
    toolBar->addAction( plain );
    auto* toolButton = new QToolButton( &owner );
    toolButton->setObjectName( "grantButton" );
    toolButton->setDefaultAction( grant );
    layout->addWidget( toolBar );
    layout->addWidget( toolButton );
    owner.resize( 400, 200 );
    owner.show();
    REQUIRE( QTest::qWaitForWindowExposed( &owner ) );
    // Both rows are on the bar itself, not in its overflow menu.
    REQUIRE( toolBar->actionGeometry( grant ).isValid() );
    REQUIRE( toolBar->actionGeometry( plain ).isValid() );
    QMenu menu( &owner );
    menu.setObjectName( "testMenu" );
    menu.addAction( plain );
    menu.addAction( grant );
    menu.popup( owner.mapToGlobal( QPoint( 0, 0 ) ) );
    REQUIRE( QTest::qWaitForWindowExposed( &menu ) );
    REQUIRE( menu.actionGeometry( grant ).isValid() );
    QSignalSpy grants( grant, &QAction::triggered );
    QSignalSpy plains( plain, &QAction::triggered );

    CommanderRequest request;
    request.action = CommanderAction::ActivateUi;
    const auto clickAt = [ & ]( const QString& name, const QPoint& point ) {
        request.objectName = name;
        request.searchText.clear();
        request.definitionPayload
            = { { "event", "click" }, { "x", point.x() }, { "y", point.y() } };
        return executeUiAutomation( &owner, request ).code;
    };
    CHECK( clickAt( "testMenu", menu.actionGeometry( grant ).center() )
           == CommanderResultCode::ExecutionFailed );
    CHECK( clickAt( "testToolBar", toolBar->actionGeometry( grant ).center() )
           == CommanderResultCode::ExecutionFailed );
    CHECK( clickAt( "grantButton", toolButton->rect().center() )
           == CommanderResultCode::ExecutionFailed );
    // Keys that would trigger a row are refused; moving between rows is not.
    request.objectName = "testMenu";
    request.definitionPayload.clear();
    request.searchText = "Return";
    CHECK( executeUiAutomation( &owner, request ).code == CommanderResultCode::ExecutionFailed );
    request.searchText = "Down";
    CHECK( executeUiAutomation( &owner, request ).ok() );
    QTest::qWait( 10 );
    CHECK( grants.count() == 0 );
    // Rows that are not user-only still work: a click on the bar is accepted, and a click on a
    // plain menu row triggers it (a menu acts on its own mouse events).
    CHECK( clickAt( "testToolBar", toolBar->actionGeometry( plain ).center() )
           == CommanderResultCode::Success );
    CHECK( clickAt( "testMenu", menu.actionGeometry( plain ).center() )
           == CommanderResultCode::Success );
    REQUIRE( ( plains.count() == 1 || plains.wait( 1000 ) ) );
    CHECK( grants.count() == 0 );
}

TEST_CASE( "UI paths distinguish duplicate names and password inspection is redacted",
           "[ui][commander]" )
{
    QWidget owner;
    QVBoxLayout layout( &owner );
    QLineEdit first;
    QLineEdit second;
    first.setObjectName( "duplicate" );
    second.setObjectName( "duplicate" );
    second.setText( "secret" );
    second.setEchoMode( QLineEdit::Password );
    layout.addWidget( &first );
    layout.addWidget( &second );
    owner.show();

    CommanderRequest request;
    request.action = CommanderAction::GetUi;
    request.objectName = "duplicate";
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::InvalidRequest );
    request.objectName.clear();
    const auto objects = executeUiAutomation( &owner, request ).payload.value( "objects" ).toList();
    QString firstPath;
    for ( const auto& object : objects ) {
        const auto data = object.toMap();
        if ( data.value( "objectName" ).toString() == "duplicate" ) {
            if ( data.value( "properties" ).toMap().value( "text" ).toString().isEmpty() ) {
                firstPath = data.value( "objectPath" ).toString();
            }
            else {
                REQUIRE( data.value( "properties" ).toMap().value( "text" ) == "<redacted>" );
            }
        }
    }
    REQUIRE( !firstPath.isEmpty() );
    request.action = CommanderAction::SetUi;
    request.objectName = firstPath;
    request.definitionPayload = { { "text", "one" } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    REQUIRE( first.text() == "one" );
    REQUIRE( second.text() == "secret" );
}

TEST_CASE( "UI commands select and edit model cells without bypassing the model",
           "[ui][commander]" )
{
    QWidget owner;
    QVBoxLayout layout( &owner );
    QTableView table;
    QStandardItemModel model( 2, 2 );
    table.setObjectName( "testTable" );
    table.setModel( &model );
    layout.addWidget( &table );
    owner.show();
    CommanderRequest request;
    request.action = CommanderAction::SetUi;
    request.objectName = "testTable";
    request.definitionPayload
        = { { "indexPath", QVariantList{ 1 } }, { "column", 1 }, { "editText", "edited" } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    REQUIRE( table.currentIndex() == model.index( 1, 1 ) );
    REQUIRE( model.data( model.index( 1, 1 ) ).toString() == "edited" );
    model.item( 1, 1 )->setCheckable( true );
    request.definitionPayload = { { "indexPath", QVariantList{ 1 } },
                                  { "column", 1 },
                                  { "checkState", int( Qt::Checked ) } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    REQUIRE( model.item( 1, 1 )->checkState() == Qt::Checked );
    request.definitionPayload = { { "indexPath", QVariantList{ 1.5 } }, { "column", 1 } };
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::InvalidRequest );
    request.definitionPayload = { { "indexPath", QVariantList{ 20 } }, { "editText", "invalid" } };
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::NotFound );
    REQUIRE( model.data( model.index( 1, 1 ) ).toString() == "edited" );
}

TEST_CASE( "Queued UI actions emit triggered and toggle exactly once", "[ui][commander]" )
{
    QWidget owner;
    QAction action( &owner );
    action.setObjectName( "testAction" );
    action.setCheckable( true );
    QSignalSpy triggers( &action, &QAction::triggered );
    CommanderRequest request;
    request.action = CommanderAction::ActivateUi;
    request.objectName = "testAction";
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    REQUIRE_FALSE( action.isChecked() );
    QTest::qWait( 10 );
    REQUIRE( action.isChecked() );
    REQUIRE( triggers.count() == 1 );
}

namespace {
class GestureWidget : public QWidget {
public:
    int presses = 0;
    int releases = 0;
    int moves = 0;
    int doubles = 0;
    int wheelDelta = 0;
    void mousePressEvent( QMouseEvent* ) override
    {
        ++presses;
    }
    void mouseReleaseEvent( QMouseEvent* ) override
    {
        ++releases;
    }
    void mouseMoveEvent( QMouseEvent* ) override
    {
        ++moves;
    }
    void mouseDoubleClickEvent( QMouseEvent* ) override
    {
        ++doubles;
    }
    void wheelEvent( QWheelEvent* event ) override
    {
        wheelDelta += event->angleDelta().y();
    }
};
} // namespace
TEST_CASE( "CLI mouse gestures reach custom rendered widgets and reject invalid coordinates",
           "[ui][commander]" )
{
    GestureWidget owner;
    owner.setObjectName( "gestureWidget" );
    owner.resize( 200, 200 );
    owner.show();
    CommanderRequest request;
    request.action = CommanderAction::ActivateUi;
    request.objectName = "gestureWidget";
    request.definitionPayload
        = { { "event", "drag" }, { "x", 10 }, { "y", 10 }, { "toX", 150 }, { "toY", 100 } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    QTest::qWait( 10 );
    REQUIRE( owner.presses == 1 );
    REQUIRE( owner.moves == 5 );
    REQUIRE( owner.releases == 1 );
    request.definitionPayload = { { "event", "wheel" }, { "delta", -120 } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    QTest::qWait( 10 );
    REQUIRE( owner.wheelDelta == -120 );
    request.definitionPayload = { { "event", "double_click" } };
    REQUIRE( executeUiAutomation( &owner, request ).ok() );
    QTest::qWait( 10 );
    REQUIRE( owner.doubles == 1 );
    request.definitionPayload = { { "event", "click" }, { "x", -1 } };
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::InvalidRequest );
    request.definitionPayload = { { "event", "drag" } };
    REQUIRE( executeUiAutomation( &owner, request ).code == CommanderResultCode::InvalidRequest );
}

TEST_CASE( "Actions destination refresh stays silent and UI choice emits a stable tab ID",
           "[ui][commander][actions]" )
{
    ActionsResponsesWindow window;
    window.show();
    auto* combo = window.findChild<QComboBox*>( "actionTabsComboBox" );
    REQUIRE( combo != nullptr );
    REQUIRE( combo->accessibleName() == "Action tabs" );
    QSignalSpy selected( &window, &ActionsResponsesWindow::actionTabSelected );
    const QVariantList tabs{
        QVariantMap{ { "tabId", "tab-a" }, { "label", "Same display name" } },
        QVariantMap{ { "tabId", "tab-b" }, { "label", "Same display name" } }
    };
    window.setActionTabs( tabs, "tab-b" );
    REQUIRE( combo->isEnabled() );
    REQUIRE( combo->count() == 2 );
    REQUIRE( combo->currentIndex() == 1 );
    REQUIRE( window.selectedActionTabId() == "tab-b" );
    REQUIRE( selected.isEmpty() );

    CommanderRequest choice;
    choice.action = CommanderAction::SetUi;
    choice.objectName = "actionTabsComboBox";
    choice.definitionPayload = { { "currentIndex", 0 } };
    REQUIRE( executeUiAutomation( &window, choice ).ok() );
    REQUIRE( window.selectedActionTabId() == "tab-a" );
    REQUIRE( selected.count() == 1 );
    REQUIRE( selected.front().front().toString() == "tab-a" );

    window.setActionTabs( tabs, "tab-b" );
    REQUIRE( window.selectedActionTabId() == "tab-b" );
    REQUIRE( selected.count() == 1 );
    window.setActionTabs( tabs, "closed-tab" );
    REQUIRE( combo->currentIndex() == -1 );
    REQUIRE( window.selectedActionTabId().isEmpty() );
    REQUIRE( selected.count() == 1 );

    window.setResponsesOnly( true );
    REQUIRE_FALSE( combo->isVisible() );
    window.setResponsesOnly( false );
    REQUIRE( combo->isVisible() );
    window.setActionTabs( {}, {} );
    REQUIRE_FALSE( combo->isEnabled() );
    REQUIRE( combo->count() == 0 );
    REQUIRE( window.selectedActionTabId().isEmpty() );
    REQUIRE( selected.count() == 1 );
}
