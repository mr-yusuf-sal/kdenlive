/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)

    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "commandserver.h"
#include "aiaudiotask.h"
#include "projectreloader.h"

#include "bin/model/markerlistmodel.hpp"
#include "bin/clipcreator.hpp"
#include "bin/projectclip.h"
#include "bin/projectfolder.h"
#include "bin/projectitemmodel.h"
#include "core.h"
#include "doc/docundostack.hpp"
#include "doc/kdenlivedoc.h"
#include "kdenlivesettings.h"
#include "mainwindow.h"
#include "project/projectmanager.h"
#include "timeline2/model/timelinefunctions.hpp"
#include "timeline2/model/timelineitemmodel.hpp"
#include "timeline2/view/timelinewidget.h"

#include <QApplication>
#include <QCoreApplication>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>

#include <algorithm>

namespace {

QJsonObject error(const QString &message)
{
    return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), message}};
}

QJsonObject done(QJsonObject data = {})
{
    data.insert(QStringLiteral("ok"), true);
    return data;
}

std::shared_ptr<TimelineItemModel> timeline()
{
    if (pCore->window() == nullptr || pCore->window()->getCurrentTimeline() == nullptr) {
        return nullptr;
    }
    return pCore->window()->getCurrentTimeline()->model();
}

QJsonArray guidesOf(const std::shared_ptr<TimelineItemModel> &model)
{
    QJsonArray guides;
    const double fps = pCore->getCurrentFps();
    QList<CommentedTime> markers = model->getGuideModel()->getAllMarkers();
    std::sort(markers.begin(), markers.end());
    for (const CommentedTime &marker : std::as_const(markers)) {
        QJsonObject guide{{QStringLiteral("name"), marker.comment()},
                          {QStringLiteral("frame"), marker.time().frames(fps)},
                          {QStringLiteral("seconds"), marker.time().seconds()},
                          {QStringLiteral("category"), marker.markerType()}};
        if (marker.hasRange()) {
            guide.insert(QStringLiteral("duration"), marker.duration().frames(fps));
        }
        guides.append(guide);
    }
    return guides;
}

/** A position in a request: a number is a frame, a string is the name of a guide. */
bool framePosition(const std::shared_ptr<TimelineItemModel> &model, const QJsonValue &value, int &frame, QString &problem)
{
    if (value.isDouble()) {
        frame = value.toInt(-1);
        if (frame < 0) {
            problem = QStringLiteral("a frame position cannot be negative");
            return false;
        }
        return true;
    }
    if (!value.isString()) {
        problem = QStringLiteral("a position is a frame number or the name of a guide");
        return false;
    }
    const QString name = value.toString().trimmed();
    const double fps = pCore->getCurrentFps();
    QList<int> found;
    const QList<CommentedTime> markers = model->getGuideModel()->getAllMarkers();
    for (const CommentedTime &marker : markers) {
        if (marker.comment().trimmed().compare(name, Qt::CaseInsensitive) == 0) {
            found << marker.time().frames(fps);
        }
    }
    if (found.isEmpty()) {
        problem = QStringLiteral("no guide is named \"%1\"").arg(name);
        return false;
    }
    if (found.size() > 1) {
        problem = QStringLiteral("%1 guides are named \"%2\"; give a frame number").arg(found.size()).arg(name);
        return false;
    }
    frame = found.first();
    return true;
}

QJsonObject stateOf(const std::shared_ptr<TimelineItemModel> &model)
{
    KdenliveDoc *doc = pCore->currentDoc();
    QJsonObject state{{QStringLiteral("project"), doc->url().toLocalFile()},
                      {QStringLiteral("modified"), doc->isModified()},
                      {QStringLiteral("fps"), pCore->getCurrentFps()},
                      {QStringLiteral("profile"), pCore->getCurrentProfilePath()},
                      {QStringLiteral("width"), pCore->getCurrentFrameSize().width()},
                      {QStringLiteral("height"), pCore->getCurrentFrameSize().height()},
                      {QStringLiteral("position"), pCore->getMonitorPosition(Kdenlive::ProjectMonitor)},
                      {QStringLiteral("duration"), model->duration()},
                      {QStringLiteral("sequence"), model->uuid().toString()},
                      {QStringLiteral("canUndo"), pCore->undoStack()->canUndo()},
                      {QStringLiteral("undoText"), pCore->undoStack()->undoText()}};
    QJsonArray tracks;
    // Top video track first, bottom audio track last, as in the window
    QList<int> trackIds = model->getTracksIds(false);
    std::sort(trackIds.begin(), trackIds.end(), [&](int a, int b) { return model->getTrackPosition(a) > model->getTrackPosition(b); });
    QList<int> audioIds = model->getTracksIds(true);
    std::sort(audioIds.begin(), audioIds.end(), [&](int a, int b) { return model->getTrackPosition(a) > model->getTrackPosition(b); });
    trackIds << audioIds;
    for (int trackId : std::as_const(trackIds)) {
        QJsonArray clips;
        const std::unordered_set<int> items = model->getItemsInRange(trackId, 0, -1, false);
        QList<int> clipIds;
        for (int item : items) {
            if (model->isClip(item)) {
                clipIds << item;
            }
        }
        std::sort(clipIds.begin(), clipIds.end(), [&](int a, int b) { return model->getClipPosition(a) < model->getClipPosition(b); });
        for (int clipId : std::as_const(clipIds)) {
            clips.append(QJsonObject{{QStringLiteral("id"), clipId},
                                     {QStringLiteral("bin"), model->getClipBinId(clipId)},
                                     {QStringLiteral("name"), model->getClipName(clipId)},
                                     {QStringLiteral("position"), model->getClipPosition(clipId)},
                                     {QStringLiteral("in"), model->getClipIn(clipId)},
                                     {QStringLiteral("length"), model->getClipPlaytime(clipId)}});
        }
        tracks.append(QJsonObject{{QStringLiteral("id"), trackId},
                                  {QStringLiteral("name"), model->getTrackTagById(trackId)},
                                  {QStringLiteral("audio"), model->isAudioTrack(trackId)},
                                  {QStringLiteral("locked"), model->trackIsLocked(trackId)},
                                  {QStringLiteral("clips"), clips}});
    }
    state.insert(QStringLiteral("tracks"), tracks);
    state.insert(QStringLiteral("guides"), guidesOf(model));
    QJsonArray bin;
    const std::vector<QString> binIds = pCore->projectItemModel()->getAllClipIds();
    for (const QString &binId : binIds) {
        auto clip = pCore->projectItemModel()->getClipByBinID(binId);
        if (clip) {
            bin.append(QJsonObject{{QStringLiteral("id"), binId}, {QStringLiteral("name"), clip->clipName()}, {QStringLiteral("url"), clip->url()}});
        }
    }
    state.insert(QStringLiteral("bin"), bin);
    return state;
}

/** Removes zone [from, to) from every track. With ripple, what comes after moves left, guides too. */
QJsonObject deleteBetween(const std::shared_ptr<TimelineItemModel> &model, int from, int to, bool ripple)
{
    if (from > to) {
        std::swap(from, to);
    }
    if (from == to) {
        return error(QStringLiteral("the two positions are the same frame"));
    }
    QVector<int> tracks;
    const std::unordered_set<int> all = model->getAllTracksIds();
    for (int trackId : all) {
        tracks << trackId;
    }
    const QPoint zone(from, to);
    Fun undo = []() { return true; };
    Fun redo = []() { return true; };
    bool ok = TimelineFunctions::extractZoneWithUndo(model, tracks, zone, !ripple, -1, {}, undo, redo);
    int removedGuides = 0;
    if (ok && ripple) {
        // Always, also with "lock guides" on: the next delete_between has to find its guides on the same frames of the film
        auto guideModel = model->getGuideModel();
        // The guide at `from` stays and now marks the cut; the ones inside and the one at `to` would land on it
        const QList<CommentedTime> inside = guideModel->getMarkersInRange(from + 1, to);
        for (const CommentedTime &guide : inside) {
            guideModel->removeMarker(guide.time(), undo, redo);
            removedGuides++;
        }
        const QList<CommentedTime> after = guideModel->getMarkersInRange(to + 1, -1);
        if (!after.isEmpty()) {
            const double fps = pCore->getCurrentFps();
            guideModel->moveMarkers(after, GenTime(to, fps), GenTime(from, fps), undo, redo);
        }
    }
    if (!ok) {
        undo();
        return error(QStringLiteral("the timeline refused the operation; nothing was changed"));
    }
    pCore->pushUndo(undo, redo, ripple ? QStringLiteral("Delete between guides") : QStringLiteral("Lift between guides"));
    return done({{QStringLiteral("from"), from},
                 {QStringLiteral("to"), to},
                 {QStringLiteral("removedFrames"), ripple ? to - from : 0},
                 {QStringLiteral("removedGuides"), removedGuides},
                 {QStringLiteral("duration"), model->duration()}});
}

} // namespace

CommandServer::CommandServer(QObject *parent)
    : QObject(parent)
{
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, [this]() {
        while (QLocalSocket *socket = m_server.nextPendingConnection()) {
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket]() {
                while (socket->canReadLine()) {
                    const QByteArray line = socket->readLine().trimmed();
                    if (line.isEmpty()) {
                        continue;
                    }
                    QJsonParseError parseError;
                    const QJsonDocument request = QJsonDocument::fromJson(line, &parseError);
                    const QJsonObject reply =
                        request.isObject() ? handle(request.object()) : error(QStringLiteral("not a JSON object: %1").arg(parseError.errorString()));
                    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
                    socket->flush();
                }
            });
        }
    });
    // A second running instance gets a name of its own
    if (!m_server.listen(QStringLiteral("kdenlive-fork"))) {
        m_server.listen(QStringLiteral("kdenlive-fork-%1").arg(QCoreApplication::applicationPid()));
    }
}

QJsonObject CommandServer::handle(const QJsonObject &request)
{
    const QString cmd = request.value(QStringLiteral("cmd")).toString();
    if (cmd == QLatin1String("ping")) {
        return done({{QStringLiteral("pid"), QCoreApplication::applicationPid()}, {QStringLiteral("pipe"), m_server.serverName()}});
    }
    KdenliveDoc *doc = pCore->currentDoc();
    auto model = timeline();
    if (pCore->closing || doc == nullptr || doc->loading || doc->closing || model == nullptr) {
        return error(QStringLiteral("no project is open and ready"));
    }
    if (cmd == QLatin1String("state")) {
        return done(stateOf(model));
    }
    if (cmd == QLatin1String("guides")) {
        return done({{QStringLiteral("fps"), pCore->getCurrentFps()}, {QStringLiteral("guides"), guidesOf(model)}});
    }
    // Everything below changes something
    if (QApplication::activeModalWidget() != nullptr) {
        return error(QStringLiteral("a dialog is open in Kdenlive; try again when it is closed"));
    }
    if (QApplication::mouseButtons() != Qt::NoButton) {
        return error(QStringLiteral("a mouse drag is in progress in Kdenlive; try again"));
    }
    QString problem;
    auto position = [&](const QString &key, int &frame) {
        if (!request.contains(key)) {
            problem = QStringLiteral("\"%1\" is missing").arg(key);
            return false;
        }
        return framePosition(model, request.value(key), frame, problem);
    };
    auto clip = [&](int &clipId) {
        clipId = request.value(QStringLiteral("clip")).toInt(-1);
        if (!model->isClip(clipId)) {
            problem = QStringLiteral("\"clip\" is not the id of a timeline clip (see the state command)");
            return false;
        }
        return true;
    };
    auto track = [&](int &trackId) {
        trackId = request.value(QStringLiteral("track")).toInt(-1);
        if (model->getAllTracksIds().count(trackId) == 0) {
            problem = QStringLiteral("\"track\" is not the id of a track (see the state command)");
            return false;
        }
        return true;
    };
    int frame = 0;
    int clipId = -1;
    int trackId = -1;

    if (cmd == QLatin1String("seek")) {
        if (!position(QStringLiteral("position"), frame)) {
            return error(problem);
        }
        pCore->seekMonitor(Kdenlive::ProjectMonitor, frame);
        return done({{QStringLiteral("position"), frame}});
    }
    if (cmd == QLatin1String("delete_between")) {
        int to = 0;
        if (!position(QStringLiteral("from"), frame) || !position(QStringLiteral("to"), to)) {
            return error(problem);
        }
        return deleteBetween(model, frame, to, request.value(QStringLiteral("ripple")).toBool(true));
    }
    if (cmd == QLatin1String("move")) {
        if (!clip(clipId) || !position(QStringLiteral("position"), frame)) {
            return error(problem);
        }
        trackId = model->getClipTrackId(clipId);
        if (request.contains(QStringLiteral("track")) && !track(trackId)) {
            return error(problem);
        }
        if (!model->requestClipMove(clipId, trackId, frame)) {
            return error(QStringLiteral("the clip cannot be moved there"));
        }
        return done({{QStringLiteral("position"), model->getClipPosition(clipId)}, {QStringLiteral("track"), model->getClipTrackId(clipId)}});
    }
    if (cmd == QLatin1String("trim")) {
        const int length = request.value(QStringLiteral("length")).toInt(-1);
        if (!clip(clipId)) {
            return error(problem);
        }
        if (length < 1) {
            return error(QStringLiteral("\"length\" is the new length in frames, at least 1"));
        }
        // "start": the left edge moves, the right edge stays
        const bool right = request.value(QStringLiteral("edge")).toString(QStringLiteral("end")) != QLatin1String("start");
        const int result = model->requestItemResize(clipId, length, right);
        if (result < 0) {
            return error(QStringLiteral("the clip cannot be resized like that"));
        }
        return done({{QStringLiteral("length"), model->getClipPlaytime(clipId)}, {QStringLiteral("position"), model->getClipPosition(clipId)}});
    }
    if (cmd == QLatin1String("cut")) {
        if (!position(QStringLiteral("position"), frame)) {
            return error(problem);
        }
        bool ok;
        if (request.contains(QStringLiteral("clip"))) {
            if (!clip(clipId)) {
                return error(problem);
            }
            ok = TimelineFunctions::requestClipCut(model, clipId, frame);
        } else {
            ok = TimelineFunctions::requestClipCutAll(model, frame);
        }
        return ok ? done() : error(QStringLiteral("nothing could be cut at that position"));
    }
    if (cmd == QLatin1String("delete")) {
        if (!clip(clipId)) {
            return error(problem);
        }
        return model->requestItemDeletion(clipId) ? done() : error(QStringLiteral("the clip could not be deleted"));
    }
    if (cmd == QLatin1String("insert")) {
        const QJsonValue binValue = request.value(QStringLiteral("bin"));
        const QString binId = binValue.isDouble() ? QString::number(binValue.toInt()) : binValue.toString();
        if (!pCore->projectItemModel()->getClipByBinID(binId)) {
            return error(QStringLiteral("\"bin\" is not the id of a bin clip (see the state command)"));
        }
        if (!track(trackId) || !position(QStringLiteral("position"), frame)) {
            return error(problem);
        }
        int newId = -1;
        if (!model->requestClipInsertion(binId, trackId, frame, newId, true, true, false)) {
            return error(QStringLiteral("the clip cannot be inserted there"));
        }
        return done({{QStringLiteral("clip"), newId}});
    }
    if (cmd == QLatin1String("add_clip")) {
        // A media file into the bin, in a folder given by name (made when it does not exist)
        const QString url = request.value(QStringLiteral("url")).toString();
        if (url.isEmpty() || !QFileInfo::exists(url)) {
            return error(QStringLiteral("\"url\" is not an existing file"));
        }
        auto bin = pCore->projectItemModel();
        Fun undo = []() { return true; };
        Fun redo = []() { return true; };
        QString folderId = bin->getRootFolder()->clipId();
        const QString folderName = request.value(QStringLiteral("folder")).toString();
        if (!folderName.isEmpty()) {
            const QString existing = bin->getFolderIdByName(folderName);
            if (!existing.isEmpty()) {
                folderId = existing;
            } else {
                QString newFolder;
                if (!bin->requestAddFolder(newFolder, folderName, folderId, undo, redo)) {
                    return error(QStringLiteral("the bin folder could not be made"));
                }
                folderId = newFolder;
            }
        }
        const QString binId = ClipCreator::createClipFromFile(QFileInfo(url).absoluteFilePath(), folderId, bin, undo, redo);
        if (binId.isEmpty() || binId == QLatin1String("-1")) {
            undo();
            return error(QStringLiteral("Kdenlive could not make a clip from that file"));
        }
        pCore->pushUndo(undo, redo, QStringLiteral("Add clip"));
        return done({{QStringLiteral("bin"), binId}, {QStringLiteral("folder"), folderId}});
    }
    if (cmd == QLatin1String("ai")) {
        // One of the "AI ses" jobs on a bin clip; the result lands in the bin when the job ends
        const QString binId = QString::number(request.value(QStringLiteral("bin")).toInt(-1));
        if (pCore->projectItemModel()->getClipByBinID(binId) == nullptr) {
            return error(QStringLiteral("\"bin\" is not a bin clip id"));
        }
        const QString name = request.value(QStringLiteral("mode")).toString();
        const QHash<QString, AiAudioTask::Mode> modes = {
            {QStringLiteral("denoise"), AiAudioTask::Denoise},     {QStringLiteral("vocals"), AiAudioTask::TwoStems},
            {QStringLiteral("stems"), AiAudioTask::FourStems},     {QStringLiteral("subtitles"), AiAudioTask::Subtitles},
            {QStringLiteral("declick"), AiAudioTask::Declick},     {QStringLiteral("loudness"), AiAudioTask::Loudness},
        };
        if (!modes.contains(name)) {
            return error(QStringLiteral("\"mode\" is one of denoise, vocals, stems, subtitles, declick, loudness"));
        }
        const int target = request.value(QStringLiteral("target")).toInt(-14);
        if (target != -14 && target != -16 && target != -23) {
            return error(QStringLiteral("\"target\" is -14, -16 or -23"));
        }
        const QString problem = AiAudioTask::startFor(binId.toInt(), modes.value(name), target);
        if (!problem.isEmpty()) {
            return error(problem);
        }
        return done({{QStringLiteral("started"), name}});
    }
    if (cmd == QLatin1String("mix")) {
        if (!clip(clipId)) {
            return error(problem);
        }
        return model->mixClip(clipId) ? done() : error(QStringLiteral("no mix could be made at that clip"));
    }
    if (cmd == QLatin1String("add_guide")) {
        if (!position(QStringLiteral("position"), frame)) {
            return error(problem);
        }
        const bool ok = model->getGuideModel()->addMarker(GenTime(frame, pCore->getCurrentFps()), request.value(QStringLiteral("name")).toString(),
                                                          request.value(QStringLiteral("category")).toInt(-1));
        return ok ? done({{QStringLiteral("frame"), frame}}) : error(QStringLiteral("the guide could not be added"));
    }
    if (cmd == QLatin1String("remove_guide")) {
        if (!position(QStringLiteral("position"), frame)) {
            return error(problem);
        }
        if (!model->getGuideModel()->hasMarker(frame)) {
            return error(QStringLiteral("there is no guide at frame %1").arg(frame));
        }
        return model->getGuideModel()->removeMarker(GenTime(frame, pCore->getCurrentFps())) ? done() : error(QStringLiteral("the guide could not be removed"));
    }
    if (cmd == QLatin1String("undo") || cmd == QLatin1String("redo")) {
        auto stack = pCore->undoStack();
        const bool undo = cmd == QLatin1String("undo");
        if (undo ? !stack->canUndo() : !stack->canRedo()) {
            return error(undo ? QStringLiteral("nothing to undo") : QStringLiteral("nothing to redo"));
        }
        const QString text = undo ? stack->undoText() : stack->redoText();
        if (undo) {
            stack->undo();
        } else {
            stack->redo();
        }
        return done({{QStringLiteral("what"), text}});
    }
    if (cmd == QLatin1String("save")) {
        if (doc->url().isEmpty()) {
            return error(QStringLiteral("the project has no file yet; save it once from the window"));
        }
        return pCore->projectManager()->saveFile() ? done({{QStringLiteral("project"), doc->url().toLocalFile()}})
                                                   : error(QStringLiteral("the project could not be saved"));
    }
    if (cmd == QLatin1String("reload")) {
        const bool reloaded = ProjectReloader::instance() != nullptr && ProjectReloader::instance()->reloadIfChanged();
        return done({{QStringLiteral("reloaded"), reloaded}});
    }
    return error(QStringLiteral("unknown command \"%1\"").arg(cmd));
}
