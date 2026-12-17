/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)
    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "projectreloader.h"
#include "commandserver.h"
#include "core.h"
#include "doc/docundostack.hpp"
#include "forkaudio.h"
#include "doc/kdenlivedoc.h"
#include "mainwindow.h"
#include "project/projectmanager.h"
#include "timeline2/view/timelinecontroller.h"
#include "timeline2/view/timelinewidget.h"

#include <KLocalizedString>
#include <KMessageBox>

#include <QApplication>
#include <QFile>
#include <QFileInfo>

static ProjectReloader *s_instance = nullptr;

ProjectReloader::ProjectReloader(ProjectManager *manager)
    : QObject(manager)
    , m_manager(manager)
{
    s_instance = this;
    // The command port lives and dies with the project manager too
    new CommandServer(this);
    // No sound output device must not take the monitors down
    ForkAudio::watch(this);
    m_timer.setInterval(500);
    connect(&m_timer, &QTimer::timeout, this, &ProjectReloader::check);
    m_timer.start();
}

ProjectReloader *ProjectReloader::instance()
{
    return s_instance;
}

ProjectReloader::Stamp ProjectReloader::stampOf(const QString &path)
{
    Stamp stamp;
    QFileInfo info(path);
    info.setCaching(false);
    if (info.exists() && info.isFile()) {
        stamp.modified = info.lastModified();
        stamp.size = info.size();
    }
    return stamp;
}

bool ProjectReloader::looksComplete(const QString &path)
{
    // A writer that does not replace the file by rename can be caught half way.
    // A complete project ends with the closing tag of the MLT document.
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const qint64 tail = qMin<qint64>(file.size(), 256);
    file.seek(file.size() - tail);
    return file.read(tail).contains("</mlt>");
}

void ProjectReloader::noteOwnSave()
{
    KdenliveDoc *doc = pCore->currentDoc();
    if (doc == nullptr || doc->url().isEmpty()) {
        return;
    }
    m_path = doc->url().toLocalFile();
    m_known = stampOf(m_path);
    m_pending = Stamp();
    m_declined = Stamp();
}

void ProjectReloader::check()
{
    if (m_busy || pCore->closing || pCore->window() == nullptr) {
        return;
    }
    KdenliveDoc *doc = pCore->currentDoc();
    if (doc == nullptr || doc->loading || doc->closing) {
        return;
    }
    const QString path = doc->url().toLocalFile();
    if (path.isEmpty()) {
        m_path.clear();
        return;
    }
    if (path != m_path) {
        // Another project was opened: what is on disk now is what was just loaded.
        m_path = path;
        m_known = stampOf(path);
        m_pending = Stamp();
        m_declined = Stamp();
        return;
    }
    const Stamp onDisk = stampOf(path);
    if (!onDisk.valid() || onDisk == m_known || onDisk == m_declined) {
        // Missing for a moment (replaced by rename), unchanged, or already refused.
        m_pending = Stamp();
        return;
    }
    if (onDisk != m_pending) {
        // Changed since the last tick: wait until it stops changing.
        m_pending = onDisk;
        return;
    }
    if (!looksComplete(path)) {
        return;
    }
    // Never pull the project away under a dialog, a drag or a running job.
    if (QApplication::activeModalWidget() != nullptr || QApplication::activePopupWidget() != nullptr || QApplication::mouseButtons() != Qt::NoButton ||
        pCore->window()->hasRunningTask()) {
        return;
    }
    reload(onDisk);
}

bool ProjectReloader::reloadIfChanged()
{
    KdenliveDoc *doc = pCore->currentDoc();
    if (m_busy || doc == nullptr || doc->loading || doc->closing || doc->url().isEmpty() || doc->url().toLocalFile() != m_path) {
        return false;
    }
    const Stamp onDisk = stampOf(m_path);
    if (!onDisk.valid() || onDisk == m_known || !looksComplete(m_path)) {
        return false;
    }
    return reload(onDisk);
}

bool ProjectReloader::reload(const Stamp &onDisk)
{
    m_busy = true;
    KdenliveDoc *doc = pCore->currentDoc();
    // Only edits ask. A project that is "modified" with a clean undo stack has only view state to
    // lose (zoom, position, the active track): that is put back after the reload anyway.
    const bool hasEdits = doc->isModified() && pCore->undoStack() != nullptr && !pCore->undoStack()->isClean();
    if (hasEdits) {
        const auto answer = KMessageBox::warningTwoActions(
            pCore->window(),
            i18n("The project file <b>%1</b> was changed on disk by another program, and you have unsaved changes here.<br/>"
                 "Loading the version on disk discards your unsaved changes.",
                 QFileInfo(m_path).fileName()),
            i18n("Project changed on disk"), KGuiItem(i18n("Load the version on disk"), QStringLiteral("view-refresh")),
            KGuiItem(i18n("Keep mine"), QStringLiteral("dialog-cancel")));
        if (answer != KMessageBox::PrimaryAction) {
            // Do not ask again for this version of the file. Saving here will overwrite it.
            m_declined = onDisk;
            m_pending = Stamp();
            m_busy = false;
            return false;
        }
    }
    // Decided here: skip the confirmation of Revert.
    doc->setModified(false);

    // What the user was looking at
    const QUuid sequence = pCore->currentTimelineId();
    const int position = pCore->getMonitorPosition(Kdenlive::ProjectMonitor);
    const int zoom = doc->zoom(sequence).x();
    QMap<QString, QString> viewProps;
    pCore->window()->getSequenceProperties(sequence, viewProps);
    const int scrollPos = viewProps.value(QStringLiteral("scrollPos"), QStringLiteral("-1")).toInt();

    m_known = onDisk;
    m_pending = Stamp();
    m_declined = Stamp();
    // Close and open again from disk, keeping the project lock (File > Revert)
    QMetaObject::invokeMethod(m_manager, "slotRevert", Qt::DirectConnection);

    doc = pCore->currentDoc();
    if (doc != nullptr && doc->url().toLocalFile() == m_path) {
        if (pCore->currentTimelineId() != sequence && doc->getTimelinesUuids().contains(sequence)) {
            pCore->window()->raiseTimeline(sequence);
        }
        if (pCore->currentTimelineId() == sequence) {
            pCore->window()->slotSetZoom(zoom);
            TimelineWidget *timeline = pCore->window()->getCurrentTimeline();
            if (timeline != nullptr && scrollPos >= 0) {
                timeline->controller()->setScrollPos(scrollPos);
            }
            pCore->seekMonitor(Kdenlive::ProjectMonitor, position);
        }
        pCore->displayMessage(i18n("Project reloaded: the file was changed on disk"), InformationMessage, 5000);
    }
    // The load itself may have taken a while; whatever is on disk now is what we hold.
    m_known = stampOf(m_path);
    m_busy = false;
    return true;
}
