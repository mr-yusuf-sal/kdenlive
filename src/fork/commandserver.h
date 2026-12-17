/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)

    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#pragma once

#include <QJsonObject>
#include <QLocalServer>
#include <QObject>

/** @class CommandServer
    @brief Fork: a local command port for the open project.

    Listens on the named pipe "kdenlive-fork" (only the current user can open it; nothing
    listens on the network). A client sends one JSON object per line, {"cmd": "...", ...},
    and gets one JSON object per line back, {"ok": true, ...} or {"ok": false, "error": "..."}.
    Commands act on the live timeline model, so they see unsaved work and every change is one
    step in the undo history. `script/fork/kdctl.py` is the client; its header lists the commands.
 */
class CommandServer : public QObject
{
public:
    explicit CommandServer(QObject *parent);

private:
    QLocalServer m_server;
    QJsonObject handle(const QJsonObject &request);
};
