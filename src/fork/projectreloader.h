/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)
    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#pragma once

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QTimer>

class ProjectManager;

/** @class ProjectReloader
    @brief Reloads the open project when its file was changed on disk by another program.

    The project file is written from the command line while it is open here. Twice a second
    the file's modification time and size are compared with what this session last read or
    wrote. A change that is not ours reloads the project (the same path as File > Revert) and
    puts the playhead, zoom, scroll position and active sequence back. With unsaved changes
    the user is asked first.

    Polling one stat() is used rather than a file system watcher: writers replace the file by
    rename, which drops a watch on Windows, and a missed event would leave a stale window.
 */
class ProjectReloader : public QObject
{
    Q_OBJECT

public:
    explicit ProjectReloader(ProjectManager *manager);
    static ProjectReloader *instance();
    /** @brief To be called right after Kdenlive itself wrote the project file. */
    void noteOwnSave();
    /** @brief Reload now if the file on disk differs from what is loaded. Returns false if nothing was reloaded. */
    bool reloadIfChanged();

private:
    struct Stamp
    {
        QDateTime modified;
        qint64 size{-1};
        bool valid() const { return size > 0; }
        bool operator==(const Stamp &other) const { return size == other.size && modified == other.modified; }
        bool operator!=(const Stamp &other) const { return !(*this == other); }
    };
    static Stamp stampOf(const QString &path);
    static bool looksComplete(const QString &path);
    void check();
    bool reload(const Stamp &onDisk);

    ProjectManager *m_manager;
    QTimer m_timer;
    /** @brief The project file the stamps below belong to. */
    QString m_path;
    /** @brief The file as this session last read or wrote it. */
    Stamp m_known;
    /** @brief A changed file seen on the previous tick; it is reloaded once it stopped changing. */
    Stamp m_pending;
    /** @brief A changed file the user chose not to load. */
    Stamp m_declined;
    bool m_busy{false};
};
