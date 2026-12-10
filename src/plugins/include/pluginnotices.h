// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// E17g2 (docs/plugin-sdk-advanced.md sections 13.3, 13.4 and 13.9): the checks of notifications,
// clipboard text, message box extras and file dialogs. Pure functions, shared by the plugin
// manager and the tests.
namespace cilogg::plugins {
constexpr int MaxNoticeIdChars = 128; // notification_id and request_id
constexpr int MaxNotificationTitleChars = 256;
constexpr int MaxNotificationTextChars = 4096;
constexpr int MaxNotificationActions = 3;
constexpr int MaxNotificationActionChars = 64; // action ids and labels
constexpr int DefaultNotificationTimeoutMs = 8000;
constexpr int MaxNoticeTimeoutMs = 24 * 3600 * 1000;
constexpr int MaxShownNotifications = 3; // per window; a fourth closes the oldest
constexpr int DefaultNotificationRateCount = 5;
constexpr int DefaultNotificationRateWindowMs = 10000;
constexpr int MaxClipboardChars = 1024 * 1024;
constexpr int MaxMessageDetailsChars = 64 * 1024;
constexpr int MaxMessageInputChars = 64 * 1024; // a multi-line value; other kinds 4,096
constexpr int MaxMessageLineChars = 4096;
constexpr int MaxMessageChoices = 64;
constexpr int MaxMessageLabelChars = 256; // check box text, choices and placeholders
constexpr int MaxFileDialogFilterChars = 1024;
constexpr int MaxFileDialogNameChars = 256;
// A file dialog's chosen paths, as JSON: a larger selection is answered as cancelled with an
// error, well under the 1 MiB a plugin's frames may hold.
constexpr int MaxFileDialogResultBytes = 512 * 1024;

// `ui/notify` without `notification_id` and `window_id`: on success the normalized notification
// (`title`, `text`, `tone`, `icon` when given, `timeout_ms`, `actions`) and an empty string.
QString checkNotification( const QJsonObject& params, QJsonObject* normalized );
// The E17g2 keys of `ui/message` (`details`, `checkbox`, `input`), added normalized to `message`.
QString checkMessageExtras( const QJsonObject& params, QJsonObject* message );
// `ui/file_dialog` without `request_id` and `window_id`: the normalized `mode`, `title`,
// `filter`, `directory` and `suggested_name`.
QString checkFileDialog( const QJsonObject& params, QJsonObject* normalized );
const QStringList& fileDialogModes();
const QStringList& messageInputKinds();
} // namespace cilogg::plugins
