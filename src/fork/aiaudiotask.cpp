/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)

    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "aiaudiotask.h"

#include "bin/bin.h"
#include "bin/clipcreator.hpp"
#include "bin/projectclip.h"
#include "bin/projectfolder.h"
#include "bin/projectitemmodel.h"
#include "core.h"
#include "kdenlivesettings.h"
#include "mainwindow.h"
#include "project/projectmanager.h"
#include "timeline2/view/timelinecontroller.h"
#include "timeline2/view/timelinewidget.h"
#include "xml/xml.hpp"

#include <KConfigGroup>
#include <KMessageBox>
#include <KMessageWidget>
#include <KSharedConfig>

#include <QAbstractItemView>
#include <QAbstractProxyModel>
#include <QAction>
#include <QDir>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMutex>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPropertyAnimation>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>

// One AI job at a time: they all want the same GPU.
static QMutex s_gpuMutex;

// Transcription with faster-whisper. Prints "PROGRESS <0-100>" lines and writes an .srt file.
static const char *s_whisperScript = R"PY(
import os, sys, glob
venv = os.path.dirname(os.path.dirname(sys.executable))
for pattern in ("Lib/site-packages/nvidia/*/bin", "Lib/site-packages/torch/lib", "Lib/site-packages/ctranslate2"):
    for folder in glob.glob(os.path.join(venv, pattern)):
        try:
            os.add_dll_directory(folder)
            os.environ["PATH"] = folder + os.pathsep + os.environ.get("PATH", "")
        except OSError:
            pass
from faster_whisper import WhisperModel

source, target, model_name = sys.argv[1], sys.argv[2], sys.argv[3]

def stamp(seconds):
    ms = int(round(seconds * 1000))
    return "%02d:%02d:%02d,%03d" % (ms // 3600000, ms // 60000 % 60, ms // 1000 % 60, ms % 1000)

MAX_SECONDS, MAX_CHARS = 7.0, 84

def pieces(segment):
    # One subtitle per sentence, and never longer than MAX_SECONDS or MAX_CHARS: cut at word boundaries
    words = segment.words or []
    if not words:
        yield segment.start, segment.end, segment.text.strip()
        return
    start, text, last = None, "", None
    for word in words:
        if start is None:
            start = word.start
        too_long = text and (word.end - start > MAX_SECONDS or len(text) + len(word.word) > MAX_CHARS)
        if too_long:
            yield start, last, text.strip()
            start, text = word.start, ""
        text += word.word
        last = word.end
        if text.rstrip()[-1:] in ".?!…" and last - start >= 1.0:
            yield start, last, text.strip()
            start, text = None, ""
    if text.strip():
        yield start, last, text.strip()

def transcribe(device, compute):
    model = WhisperModel(model_name, device=device, compute_type=compute)
    segments, info = model.transcribe(source, beam_size=5, vad_filter=True, word_timestamps=True)
    lines = []
    for segment in segments:
        for begin, end, text in pieces(segment):
            # A word stretched over a pause must not hold its subtitle on screen
            end = min(end, begin + MAX_SECONDS)
            if text:
                lines.append("%d\n%s --> %s\n%s\n" % (len(lines) + 1, stamp(begin), stamp(end), text))
        if info.duration:
            print("PROGRESS %d" % min(100, int(100 * segment.end / info.duration)), flush=True)
    return lines

try:
    lines = transcribe("cuda", "float16")
except Exception as error:
    print("CUDA failed (%s), using the CPU" % error, flush=True)
    lines = transcribe("cpu", "int8")
with open(target, "w", encoding="utf-8") as handle:
    handle.write("\n".join(lines))
print("PROGRESS 100", flush=True)
)PY";

AiAudioTask::AiAudioTask(const ObjectId &owner, Mode mode, int target, int in, int out, QObject *object)
    : AbstractTask(owner, AbstractTask::TRANSCODEJOB, object)
    , m_mode(mode)
    , m_target(target)
    , m_inPoint(in)
    , m_outPoint(out)
{
    switch (mode) {
    case Denoise:
        m_description = QStringLiteral("AI ses: gürültü temizleme");
        m_doing = QStringLiteral("gürültü temizleniyor");
        break;
    case TwoStems:
        m_description = QStringLiteral("AI ses: vokal / müzik ayırma");
        m_doing = QStringLiteral("vokal ve müzik ayrılıyor");
        break;
    case FourStems:
        m_description = QStringLiteral("AI ses: 4 parçaya ayırma");
        m_doing = QStringLiteral("4 parçaya ayrılıyor");
        break;
    case Subtitles:
        m_description = QStringLiteral("AI ses: altyazı");
        m_doing = QStringLiteral("altyazı çıkarılıyor");
        break;
    case Declick:
        m_description = QStringLiteral("AI ses: tık ve nefes azaltma");
        m_doing = QStringLiteral("tık ve nefes azaltılıyor");
        break;
    case Loudness:
        m_description = QStringLiteral("AI ses: ses seviyesi %1 LUFS").arg(target);
        m_doing = QStringLiteral("ses seviyesi eşitleniyor");
        break;
    }
}

QString AiAudioTask::venvPath()
{
    const QString fromEnv = qEnvironmentVariable("KDENLIVE_AI_VENV");
    if (!fromEnv.isEmpty()) {
        return QDir::fromNativeSeparators(fromEnv);
    }
    KConfigGroup group(KSharedConfig::openConfig(), QStringLiteral("Fork"));
    return QDir::fromNativeSeparators(group.readEntry("aiAudioVenv", QStringLiteral("C:/Users/celeb/tools/kurgu-venv")));
}

QAction *AiAudioTask::menuAction(QObject *parent)
{
    static QAction *action = nullptr;
    if (action) {
        return action;
    }
    action = new QAction(QIcon::fromTheme(QStringLiteral("audio-volume-high")), QStringLiteral("AI ses"), parent);
    auto *menu = new QMenu(qobject_cast<QWidget *>(parent));
    QObject::connect(parent, &QObject::destroyed, menu, &QObject::deleteLater);
    const QList<std::pair<QString, Mode>> entries = {
        {QStringLiteral("Gürültüyü temizle (DeepFilterNet)"), Denoise},
        {QStringLiteral("Vokal ve müziği ayır (Demucs)"), TwoStems},
        {QStringLiteral("4 parçaya ayır: vokal, davul, bas, diğer (Demucs)"), FourStems},
        {QStringLiteral("Altyazı çıkar (Whisper)"), Subtitles},
    };
    for (const auto &entry : entries) {
        const Mode mode = entry.second;
        QObject::connect(menu->addAction(entry.first), &QAction::triggered, menu, [mode]() { AiAudioTask::start(mode); });
    }
    menu->addSeparator();
    QObject::connect(menu->addAction(QStringLiteral("Tık, ağız sesi ve nefesi azalt")), &QAction::triggered, menu, []() { AiAudioTask::start(Declick); });
    const QList<std::pair<QString, int>> targets = {
        {QStringLiteral("Ses seviyesini eşitle: -14 LUFS (YouTube)"), -14},
        {QStringLiteral("Ses seviyesini eşitle: -16 LUFS (podcast)"), -16},
        {QStringLiteral("Ses seviyesini eşitle: -23 LUFS (TV, EBU R128)"), -23},
    };
    for (const auto &entry : targets) {
        const int target = entry.second;
        QObject::connect(menu->addAction(entry.first), &QAction::triggered, menu, [target]() { AiAudioTask::start(Loudness, target); });
    }
    action->setMenu(menu);
    return action;
}

QString AiAudioTask::startFor(int clipId, Mode mode, int target)
{
    const QString venv = venvPath();
    if (mode != Declick && mode != Loudness && !QFileInfo::exists(venv + QStringLiteral("/Scripts/python.exe"))) {
        return QStringLiteral("no Python environment at %1").arg(QDir::toNativeSeparators(venv));
    }
    const ObjectId owner(KdenliveObjectType::BinClip, clipId, QUuid());
    pCore->taskManager.startTask(clipId, new AiAudioTask(owner, mode, target, -1, -1, pCore->bin()));
    return QString();
}

void AiAudioTask::start(Mode mode, int target)
{
    const QString venv = venvPath();
    const bool needsVenv = mode != Declick && mode != Loudness;
    if (needsVenv && !QFileInfo::exists(venv + QStringLiteral("/Scripts/python.exe"))) {
        pCore->displayBinMessage(QStringLiteral("AI ses: Python ortamı bulunamadı: %1").arg(QDir::toNativeSeparators(venv)), int(KMessageWidget::Warning));
        return;
    }
    const std::vector<QString> binIds = pCore->activeBin()->selectedClipsIds(true);
    for (const QString &id : binIds) {
        int in = -1;
        int out = -1;
        int clipId = id.toInt();
        if (id.contains(QLatin1Char('/'))) {
            // A zone of a clip: binId/in/out
            const QStringList binData = id.split(QLatin1Char('/'));
            if (binData.size() < 3) {
                continue;
            }
            clipId = binData.first().toInt();
            in = binData.at(1).toInt();
            out = binData.at(2).toInt();
        }
        const ObjectId owner(KdenliveObjectType::BinClip, clipId, QUuid());
        pCore->taskManager.startTask(clipId, new AiAudioTask(owner, mode, target, in, out, pCore->bin()));
    }
}

// The status bar's job message, with its own small progress bar. Any thread.
static void showStatus(const QString &text, MessageType type, int progress)
{
    QMetaObject::invokeMethod(pCore.get(), [text, type, progress]() { pCore->displayMessage(text, type, progress); }, Qt::QueuedConnection);
}

void AiAudioTask::setProgress(int value, bool estimated)
{
    value = qBound(0, value, 100);
    if (value == m_progress) {
        return;
    }
    m_progress = value;
    if (m_clipPointer) {
        // The bar on the clip in the bin, and the job list on the clip monitor (with its cancel button)
        QMetaObject::invokeMethod(m_clipPointer, "updateJobProgress");
    }
    if (value < 100) {
        QString text = QStringLiteral("AI ses: %1…").arg(m_doing);
        if (!estimated) {
            text.append(QStringLiteral(" %%1").arg(value));
        }
        showStatus(text, ProcessingJobMessage, value);
    }
}

void AiAudioTask::fail(const QString &message)
{
    if (m_isCanceled) {
        showStatus(QStringLiteral("AI ses: iptal edildi."), OperationCompletedMessage, 100);
        return;
    }
    // The tool's last words, under the message
    static const QRegularExpression lineBreak(QStringLiteral("[\\r\\n]+"));
    QStringList lines;
    const QStringList all = m_log.split(lineBreak, Qt::SkipEmptyParts);
    for (auto it = all.crbegin(); it != all.crend() && lines.size() < 3; ++it) {
        const QString line = it->trimmed();
        if (!line.isEmpty() && !line.startsWith(QLatin1String("> "))) {
            lines.prepend(line.size() > 160 ? line.left(160) + QStringLiteral("…") : line);
        }
    }
    QString text = message.toHtmlEscaped();
    if (!lines.isEmpty()) {
        text.append(QStringLiteral("<br/><small>%1</small>").arg(lines.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QLatin1String("<br/>"))));
    }
    const QString log = m_log.right(6000);
    QMetaObject::invokeMethod(
        pCore.get(),
        [message, text, log]() {
            // First the job message leaves the status bar, then the error takes its place
            pCore->displayMessage(message, ProcessingJobMessage, 100);
            pCore->displayMessage(message, ErrorMessage);
            auto *showLog = new QAction(QIcon::fromTheme(QStringLiteral("text-x-log")), QStringLiteral("Günlüğü göster"), pCore->window());
            QObject::connect(showLog, &QAction::triggered, pCore->window(),
                             [log]() { KMessageBox::error(pCore->window(), log.toHtmlEscaped().replace(QLatin1Char('\n'), QLatin1String("<br/>")), QStringLiteral("AI ses günlüğü")); });
            Q_EMIT pCore->displayBinMessage(text, int(KMessageWidget::Error), {showLog}, true);
        },
        Qt::QueuedConnection);
}

// A short flash over a clip in the bin, when the open view shows it.
static void flashClip(const QString &binId)
{
    auto clip = pCore->projectItemModel()->getClipByBinID(binId);
    if (!clip || !pCore->bin()) {
        return;
    }
    const QModelIndex source = pCore->projectItemModel()->getIndexFromItem(clip);
    const QList<QAbstractItemView *> views = pCore->bin()->findChildren<QAbstractItemView *>();
    for (QAbstractItemView *view : views) {
        auto *proxy = qobject_cast<QAbstractProxyModel *>(view->model());
        if (!proxy || proxy->sourceModel() != pCore->projectItemModel().get() || !view->isVisible()) {
            continue;
        }
        const QModelIndex index = proxy->mapFromSource(source);
        if (!index.isValid()) {
            continue;
        }
        view->scrollTo(index, QAbstractItemView::EnsureVisible);
        const QRect rect = view->visualRect(index).intersected(view->viewport()->rect());
        if (rect.width() < 4 || rect.height() < 4) {
            continue;
        }
        auto *flash = new QWidget(view->viewport());
        flash->setAttribute(Qt::WA_TransparentForMouseEvents);
        flash->setAutoFillBackground(true);
        QPalette palette = flash->palette();
        QColor colour = view->palette().color(QPalette::Highlight);
        colour.setAlpha(150);
        palette.setColor(QPalette::Window, colour);
        flash->setPalette(palette);
        flash->setGeometry(rect);
        auto *effect = new QGraphicsOpacityEffect(flash);
        flash->setGraphicsEffect(effect);
        auto *fade = new QPropertyAnimation(effect, "opacity", flash);
        fade->setDuration(1800);
        fade->setKeyValueAt(0, 1.0);
        fade->setKeyValueAt(0.25, 0.3);
        fade->setKeyValueAt(0.5, 1.0);
        fade->setKeyValueAt(1, 0.0);
        QObject::connect(fade, &QPropertyAnimation::finished, flash, &QObject::deleteLater);
        flash->show();
        fade->start();
    }
}

// The "done" message in the bin, with its buttons. Main thread.
static void showDone(const QString &text, const QString &sourceId, const QStringList &newIds, bool offerReplace)
{
    if (!pCore->window() || newIds.isEmpty()) {
        return;
    }
    QList<QAction *> actions;
    const QString first = newIds.first();
    auto *show = new QAction(QIcon::fromTheme(QStringLiteral("edit-find")), QStringLiteral("Göster"), pCore->window());
    QObject::connect(show, &QAction::triggered, pCore->window(), [text, sourceId, newIds, offerReplace, first]() {
        if (!pCore->projectItemModel()->getClipByBinID(first)) {
            pCore->displayMessage(QStringLiteral("AI ses: bu klip artık proje kutusunda yok."), ErrorMessage);
            return;
        }
        pCore->bin()->selectClipById(first);
        QTimer::singleShot(250, pCore->window(), [newIds]() {
            for (const QString &id : newIds) {
                flashClip(id);
            }
        });
        // The bin closes its message on any button: put it back, "replace" is still wanted after a listen
        QTimer::singleShot(700, pCore->window(), [text, sourceId, newIds, offerReplace]() { showDone(text, sourceId, newIds, offerReplace); });
    });
    actions << show;
    if (offerReplace) {
        auto *replace = new QAction(QIcon::fromTheme(QStringLiteral("edit-find-replace")), QStringLiteral("Zaman çizelgesinde değiştir"), pCore->window());
        QObject::connect(replace, &QAction::triggered, pCore->window(), [sourceId, first]() {
            auto source = pCore->projectItemModel()->getClipByBinID(sourceId);
            if (!source || !pCore->projectItemModel()->getClipByBinID(first)) {
                pCore->displayMessage(QStringLiteral("AI ses: klip artık proje kutusunda yok."), ErrorMessage);
                return;
            }
            if (source->timelineInstances().isEmpty()) {
                pCore->displayMessage(QStringLiteral("AI ses: \"%1\" açık zaman çizelgesinde kullanılmıyor.").arg(source->clipName()), ErrorMessage);
                return;
            }
            // The sound of every use of the source clip in the open sequence, as one undo step
            pCore->projectManager()->replaceTimelineInstances(sourceId, first, true, false);
        });
        actions << replace;
    }
    Q_EMIT pCore->displayBinMessage(text, int(KMessageWidget::Positive), actions, true);
}

// The result files into the bin: in the source clip's folder, named after it (so they sort next to it),
// one undo step. Then the "done" message. Main thread.
static void addResults(const QString &sourceId, const QString &folderId, const QList<std::pair<QString, QString>> &results, const QString &doneText,
                       bool offerReplace)
{
    auto model = pCore->projectItemModel();
    if (!model || !pCore->bin()) {
        return;
    }
    const QString folder = model->getFolderByBinId(folderId) ? folderId : QStringLiteral("-1");
    struct State
    {
        QStringList ready;
        int answers{0};
        int requested{-1};
    };
    auto state = std::make_shared<State>();
    auto announce = [state, sourceId, doneText, offerReplace]() {
        if (state->requested < 0 || state->answers < state->requested || state->ready.isEmpty()) {
            return;
        }
        state->requested = -1;
        // Like a stock clip job: the new clip is selected when the source still is
        auto selected = pCore->bin()->getFirstSelectedClip();
        if (selected && selected->clipId() == sourceId) {
            pCore->bin()->selectClipById(state->ready.first());
        }
        const QStringList ids = state->ready;
        QTimer::singleShot(300, pCore->window(), [ids]() {
            for (const QString &id : ids) {
                flashClip(id);
            }
        });
        showDone(doneText, sourceId, ids, offerReplace && ids.size() == 1);
    };
    Fun undo = []() { return true; };
    Fun redo = []() { return true; };
    int requested = 0;
    for (const auto &result : results) {
        QDomDocument xml = ClipCreator::getXmlFromUrl(result.first);
        if (xml.isNull()) {
            continue;
        }
        QDomElement producer = xml.documentElement();
        Xml::addXmlProperties(producer, std::unordered_map<QString, QString>{{QStringLiteral("kdenlive:clipname"), result.second}});
        QString id;
        const QString name = result.second;
        if (model->requestAddBinClip(id, producer, folder, undo, redo, [state, announce, name](const QString &binId) {
                state->answers++;
                if (!binId.isEmpty() && binId != QLatin1String("-1")) {
                    state->ready << binId;
                    // The name in the XML is shown in the bin but does not reach the saved project;
                    // on the producer, where a rename by hand puts it, it does.
                    if (auto clip = pCore->projectItemModel()->getClipByBinID(binId)) {
                        clip->setProducerProperty(QStringLiteral("kdenlive:clipname"), name);
                    }
                }
                announce();
            })) {
            requested++;
        }
    }
    if (requested == 0) {
        pCore->displayMessage(QStringLiteral("AI ses: sonuç proje kutusuna eklenemedi."), ErrorMessage);
        return;
    }
    pCore->pushUndo(undo, redo, QStringLiteral("AI ses: klip ekle"));
    state->requested = requested;
    announce();
}

bool AiAudioTask::runProcess(const QString &program, const QStringList &args, int from, int to, double durationSeconds, double estimateSeconds)
{
    QProcess process;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    // The tools call ffmpeg and each other by name.
    const QString extraPath = QDir::toNativeSeparators(venvPath() + QStringLiteral("/Scripts")) + QLatin1Char(';') +
                              QDir::toNativeSeparators(QFileInfo(KdenliveSettings::ffmpegpath()).absolutePath());
    env.insert(QStringLiteral("PATH"), extraPath + QLatin1Char(';') + env.value(QStringLiteral("PATH")));
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    env.insert(QStringLiteral("PYTHONUNBUFFERED"), QStringLiteral("1"));
    env.remove(QStringLiteral("PYTHONHOME"));
    env.remove(QStringLiteral("PYTHONPATH"));
    process.setProcessEnvironment(env);
    process.setProcessChannelMode(QProcess::MergedChannels);
    m_log.append(QStringLiteral("\n> %1 %2\n").arg(program, args.join(QLatin1Char(' '))));
    process.start(program, args, QIODevice::ReadOnly);
    if (!process.waitForStarted(10000)) {
        m_log.append(process.errorString());
        return false;
    }
    AbstractTask::setPreferredPriority(process.processId());
    // tqdm bars ("42%|"), our own script ("PROGRESS 42") and ffmpeg ("time=00:01:02.5")
    static const QRegularExpression percent(QStringLiteral(R"((\d{1,3})%\|)"));
    static const QRegularExpression ours(QStringLiteral(R"(PROGRESS (\d{1,3}))"));
    static const QRegularExpression ffmpegTime(QStringLiteral(R"(time=(\d+):(\d+):(\d+(?:\.\d+)?))"));
    bool reported = false;
    QElapsedTimer clock;
    clock.start();
    auto readOutput = [&]() {
        const QString text = QString::fromUtf8(process.readAll());
        if (text.isEmpty()) {
            return;
        }
        m_log.append(text);
        int value = -1;
        for (const QRegularExpression *expression : {&percent, &ours}) {
            auto it = expression->globalMatch(text);
            while (it.hasNext()) {
                value = it.next().captured(1).toInt();
            }
        }
        if (value < 0 && durationSeconds > 0) {
            auto it = ffmpegTime.globalMatch(text);
            while (it.hasNext()) {
                const auto match = it.next();
                const double seconds = match.captured(1).toInt() * 3600 + match.captured(2).toInt() * 60 + match.captured(3).toDouble();
                value = int(100 * seconds / durationSeconds);
            }
        }
        if (value >= 0) {
            reported = true;
            setProgress(from + (to - from) * qMin(value, 100) / 100);
        }
    };
    while (!process.waitForFinished(250)) {
        if (process.state() == QProcess::NotRunning) {
            break;
        }
        readOutput();
        if (!reported && estimateSeconds > 0) {
            // A silent tool: the bar follows the clock, fast at first, and stops short of the end
            const double part = 1.0 - std::exp(-(clock.elapsed() / 1000.0) / estimateSeconds);
            setProgress(from + int((to - from) * 0.95 * part), true);
        }
        if (m_isCanceled) {
            process.kill();
            process.waitForFinished(5000);
            return false;
        }
    }
    readOutput();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

// A path that does not exist yet: base.ext, then base-2.ext, base-3.ext… The label gets the
// same number ("temiz 2"), so a second run on a clip does not make a second clip of one name.
static QString freePath(const QDir &dir, const QString &base, const QString &extension, QString *label = nullptr)
{
    QString path = dir.absoluteFilePath(base + extension);
    int index = 1;
    while (QFileInfo::exists(path)) {
        index++;
        path = dir.absoluteFilePath(QStringLiteral("%1-%2%3").arg(base).arg(index).arg(extension));
    }
    if (label && index > 1) {
        *label = QStringLiteral("%1 %2").arg(*label).arg(index);
    }
    return path;
}

void AiAudioTask::run()
{
    AbstractTaskDone whenFinished(m_owner.itemId, this);
    if (m_isCanceled || pCore->taskManager.isBlocked()) {
        return;
    }
    QMutexLocker lock(&m_runMutex);
    auto binClip = pCore->projectItemModel()->getClipByBinID(QString::number(m_owner.itemId));
    if (!binClip) {
        return;
    }
    m_clipPointer = binClip.get();
    const QString source = binClip->url();
    const QString clipName = binClip->clipName();
    const QString folderId = binClip->parent()->clipId();
    const QString clipId = QString::number(m_owner.itemId);
    const double fps = pCore->getCurrentFps();
    double duration = binClip->duration().seconds();
    binClip.reset();
    if (!QFileInfo::exists(source)) {
        fail(QStringLiteral("AI ses: bu klibin dosyası yok."));
        return;
    }
    // Wait for the GPU. Until then the job is "pending": the clip shows the pause mark, not a bar.
    for (bool told = false; !s_gpuMutex.tryLock(300);) {
        if (m_isCanceled) {
            return;
        }
        if (!told) {
            told = true;
            showStatus(QStringLiteral("AI ses: sırada bekliyor (%1)…").arg(clipName), InformationMessage, -1);
        }
    }
    struct Unlock
    {
        ~Unlock() { s_gpuMutex.unlock(); }
    } unlock;
    m_running = true;
    setProgress(0);

    const QString scripts = venvPath() + QStringLiteral("/Scripts/");
    const QFileInfo sourceInfo(source);
    const QDir targetDir = sourceInfo.absoluteDir();
    const QString base = sourceInfo.completeBaseName();
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        fail(QStringLiteral("AI ses: geçici klasör açılamadı."));
        return;
    }

    // 1. The clip's audio as a 48 kHz wav (the rate DeepFilterNet works at)
    const QString wav = tmp.filePath(QStringLiteral("in.wav"));
    QStringList ffmpegArgs = {QStringLiteral("-y"), QStringLiteral("-nostdin"), QStringLiteral("-stats")};
    if (m_inPoint > -1) {
        ffmpegArgs << QStringLiteral("-ss") << QString::number(m_inPoint / fps, 'f', 3);
    }
    ffmpegArgs << QStringLiteral("-i") << source;
    if (m_inPoint > -1 && m_outPoint > m_inPoint) {
        duration = (m_outPoint - m_inPoint) / fps;
        ffmpegArgs << QStringLiteral("-t") << QString::number(duration, 'f', 3);
    }
    ffmpegArgs << QStringLiteral("-vn") << QStringLiteral("-sn") << QStringLiteral("-dn") << QStringLiteral("-ar") << QStringLiteral("48000")
               << QStringLiteral("-c:a") << QStringLiteral("pcm_s16le") << wav;
    if (!runProcess(KdenliveSettings::ffmpegpath(), ffmpegArgs, 0, 8, duration) || QFileInfo(wav).size() < 100) {
        fail(QStringLiteral("AI ses: klibin sesi çıkarılamadı (ses kanalı var mı?)."));
        return;
    }
    setProgress(8);

    // 2. The tool
    // Each result: its file, and the name of its clip in the bin ("original — temiz")
    QList<std::pair<QString, QString>> results;
    QString done;
    auto named = [&clipName](const QString &what) { return QStringLiteral("%1 — %2").arg(clipName, what); };
    const QString outDir = tmp.filePath(QStringLiteral("out"));
    QDir().mkpath(outDir);
    if (m_mode == Denoise) {
        // DeepFilterNet writes 16 bit: a source that already touches full scale comes out clipped.
        // So a hot source goes in 3 dB under full scale (the result keeps that level).
        QString source = wav;
        const int detectStart = m_log.size();
        static const QRegularExpression maxVolume(QStringLiteral(R"(max_volume:\s+(-?\d+(?:\.\d+)?) dB)"));
        if (runProcess(KdenliveSettings::ffmpegpath(),
                       {QStringLiteral("-nostdin"), QStringLiteral("-i"), wav, QStringLiteral("-af"), QStringLiteral("volumedetect"), QStringLiteral("-f"),
                        QStringLiteral("null"), QStringLiteral("NUL")},
                       8, 8)) {
            const QRegularExpressionMatch match = maxVolume.match(m_log.mid(detectStart));
            const double peak = match.hasMatch() ? match.captured(1).toDouble() : -99;
            if (peak > -3.0) {
                const QString quieter = tmp.filePath(QStringLiteral("in-3db.wav"));
                if (runProcess(KdenliveSettings::ffmpegpath(),
                               {QStringLiteral("-y"), QStringLiteral("-nostdin"), QStringLiteral("-i"), wav, QStringLiteral("-af"),
                                QStringLiteral("volume=%1dB").arg(-3.0 - peak, 0, 'f', 2), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), quieter},
                               8, 10, duration) &&
                    QFileInfo(quieter).size() > 100) {
                    source = quieter;
                }
            }
        }
        // deepFilter prints no progress: a few seconds to load the model, then far faster than real time
        if (!runProcess(scripts + QStringLiteral("deepFilter.exe"), {source, QStringLiteral("-o"), outDir}, 10, 98, 0, 4.0 + duration * 0.08)) {
            fail(QStringLiteral("AI ses: DeepFilterNet başarısız oldu."));
            return;
        }
        const QStringList made = QDir(outDir).entryList({QStringLiteral("*.wav")}, QDir::Files);
        if (made.isEmpty()) {
            fail(QStringLiteral("AI ses: DeepFilterNet dosya üretmedi."));
            return;
        }
        QString label = QStringLiteral("temiz");
        const QString target = freePath(targetDir, base + QStringLiteral("-temiz"), QStringLiteral(".wav"), &label);
        if (QFile::copy(QDir(outDir).absoluteFilePath(made.first()), target)) {
            results.append({target, named(label)});
        }
        done = QStringLiteral("Gürültü temizlendi: %1 (%2)").arg(clipName, label);
    } else if (m_mode == Declick) {
        // Clicks and mouth noise are short impulses: adeclick rebuilds them from their surroundings.
        // Breaths are not cut out (that sounds chopped): below the threshold the level drops by about
        // 9 dB with a soft knee and a slow release, so they stay in place but quiet.
        const QString filter = QStringLiteral("highpass=f=60,adeclick=w=40:o=75:t=3,agate=threshold=0.012:ratio=2:range=0.35:attack=8:release=250:knee=6");
        const QString made = tmp.filePath(QStringLiteral("declick.wav"));
        const QStringList args = {QStringLiteral("-y"),  QStringLiteral("-nostdin"), QStringLiteral("-stats"),     QStringLiteral("-i"), wav,
                                  QStringLiteral("-af"), filter,                     QStringLiteral("-c:a"),       QStringLiteral("pcm_s16le"), made};
        if (!runProcess(KdenliveSettings::ffmpegpath(), args, 8, 98, duration) || QFileInfo(made).size() < 100) {
            fail(QStringLiteral("AI ses: tık ve nefes azaltma başarısız oldu."));
            return;
        }
        QString label = QStringLiteral("tıksız");
        const QString target = freePath(targetDir, base + QStringLiteral("-tiksiz"), QStringLiteral(".wav"), &label);
        if (QFile::copy(made, target)) {
            results.append({target, named(label)});
        }
        done = QStringLiteral("Tık ve nefes azaltıldı: %1 (%2)").arg(clipName, label);
    } else if (m_mode == Loudness) {
        // Two passes: measure, then correct with the measured values (linear gain where the peak allows it)
        const QString goal = QStringLiteral("loudnorm=I=%1:TP=-1.5:LRA=11").arg(m_target);
        const int logStart = m_log.size();
        const QString nullSink = QStringLiteral("NUL");
        if (!runProcess(KdenliveSettings::ffmpegpath(),
                        {QStringLiteral("-nostdin"), QStringLiteral("-stats"), QStringLiteral("-i"), wav, QStringLiteral("-af"),
                         goal + QStringLiteral(":print_format=json"), QStringLiteral("-f"), QStringLiteral("null"), nullSink},
                        8, 50, duration)) {
            fail(QStringLiteral("AI ses: ses seviyesi ölçülemedi."));
            return;
        }
        const QString measured = m_log.mid(logStart);
        const int open = measured.lastIndexOf(QLatin1Char('{'));
        const int close = measured.lastIndexOf(QLatin1Char('}'));
        const QJsonObject values = open >= 0 && close > open ? QJsonDocument::fromJson(measured.mid(open, close - open + 1).toUtf8()).object() : QJsonObject();
        const QString inputI = values.value(QStringLiteral("input_i")).toString();
        if (inputI.isEmpty() || inputI.contains(QLatin1String("inf"))) {
            fail(QStringLiteral("AI ses: ses seviyesi ölçülemedi (klip sessiz olabilir)."));
            return;
        }
        const QString filter = goal + QStringLiteral(":measured_I=%1:measured_TP=%2:measured_LRA=%3:measured_thresh=%4:offset=%5:linear=true:print_format=summary")
                                          .arg(inputI, values.value(QStringLiteral("input_tp")).toString(), values.value(QStringLiteral("input_lra")).toString(),
                                               values.value(QStringLiteral("input_thresh")).toString(), values.value(QStringLiteral("target_offset")).toString());
        QString made = tmp.filePath(QStringLiteral("loud.wav"));
        // loudnorm works at 192 kHz inside: bring the result back to 48 kHz
        if (!runProcess(KdenliveSettings::ffmpegpath(),
                        {QStringLiteral("-y"), QStringLiteral("-nostdin"), QStringLiteral("-stats"), QStringLiteral("-i"), wav, QStringLiteral("-af"), filter,
                         QStringLiteral("-ar"), QStringLiteral("48000"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), made},
                        50, 80, duration) ||
            QFileInfo(made).size() < 100) {
            fail(QStringLiteral("AI ses: ses seviyesi eşitlenemedi."));
            return;
        }
        // When the gain does not fit under the peak limit, loudnorm switches to its dynamic mode and
        // lands up to 2 LU off the target. So the result is measured, and the rest is closed with a
        // plain gain and a limiter, until it is within 0.3 LU (at most 4 tries, the closest one wins).
        static const QRegularExpression integrated(QStringLiteral(R"(I:\s+(-?\d+(?:\.\d+)?) LUFS)"));
        static const QRegularExpression peak(QStringLiteral(R"(Peak:\s+(-?\d+(?:\.\d+)?) dBFS)"));
        double loudness = 0;
        double truePeak = 0;
        auto measure = [&](const QString &file) {
            const int start = m_log.size();
            if (!runProcess(KdenliveSettings::ffmpegpath(),
                            {QStringLiteral("-nostdin"), QStringLiteral("-i"), file, QStringLiteral("-af"), QStringLiteral("ebur128=peak=true:framelog=verbose"),
                             QStringLiteral("-f"), QStringLiteral("null"), nullSink},
                            80, 80)) {
                return false;
            }
            const QString text = m_log.mid(start);
            const QString summary = text.mid(text.lastIndexOf(QLatin1String("Summary:")));
            const QRegularExpressionMatch i = integrated.match(summary);
            const QRegularExpressionMatch p = peak.match(summary);
            if (!i.hasMatch()) {
                return false;
            }
            loudness = i.captured(1).toDouble();
            truePeak = p.hasMatch() ? p.captured(1).toDouble() : 0;
            return true;
        };
        if (measure(made)) {
            const QString base2 = made;
            double best = qAbs(m_target - loudness);
            double gain = 0;
            for (int attempt = 0; attempt < 4 && qAbs(m_target - loudness) > 0.3 && !m_isCanceled; attempt++) {
                // Near the limiter a part of the gain is eaten, so the step is taken larger there
                const double step = m_target - loudness;
                gain += step * ((step > 0 && (attempt > 0 || truePeak > -2.6)) ? 1.5 : 1.0);
                const QString fixed = tmp.filePath(QStringLiteral("loud-fix%1.wav").arg(attempt));
                if (!runProcess(KdenliveSettings::ffmpegpath(),
                                {QStringLiteral("-y"), QStringLiteral("-nostdin"), QStringLiteral("-stats"), QStringLiteral("-i"), base2, QStringLiteral("-af"),
                                 QStringLiteral("volume=%1dB,alimiter=limit=0.794:level=false:attack=5:release=50").arg(gain, 0, 'f', 2),
                                 QStringLiteral("-ar"), QStringLiteral("48000"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), fixed},
                                80 + attempt * 4, 84 + attempt * 4, duration) ||
                    !measure(fixed)) {
                    break;
                }
                if (qAbs(m_target - loudness) < best) {
                    best = qAbs(m_target - loudness);
                    made = fixed;
                }
            }
        }
        // A real minus sign, as loudness is written
        QString level = QStringLiteral("−%1 LUFS").arg(-m_target);
        const QString target = freePath(targetDir, QStringLiteral("%1-lufs%2").arg(base).arg(-m_target), QStringLiteral(".wav"), &level);
        if (QFile::copy(made, target)) {
            results.append({target, named(level)});
        }
        done = QStringLiteral("Ses seviyesi eşitlendi: %1 (%2)").arg(clipName, level);
    } else if (m_mode == TwoStems || m_mode == FourStems) {
        QStringList args = {QStringLiteral("-n"), QStringLiteral("htdemucs"), QStringLiteral("-o"), outDir};
        if (m_mode == TwoStems) {
            args << QStringLiteral("--two-stems") << QStringLiteral("vocals");
        }
        args << wav;
        if (!runProcess(scripts + QStringLiteral("demucs.exe"), args, 8, 98)) {
            fail(QStringLiteral("AI ses: Demucs başarısız oldu."));
            return;
        }
        const QDir stems(outDir + QStringLiteral("/htdemucs/in"));
        const QMap<QString, QString> names = {{QStringLiteral("vocals"), QStringLiteral("vokal")},
                                              {QStringLiteral("no_vocals"), QStringLiteral("muzik")},
                                              {QStringLiteral("drums"), QStringLiteral("davul")},
                                              {QStringLiteral("bass"), QStringLiteral("bas")},
                                              {QStringLiteral("other"), QStringLiteral("diger")}};
        const QMap<QString, QString> labels = {{QStringLiteral("vocals"), QStringLiteral("vokal")},
                                               {QStringLiteral("no_vocals"), QStringLiteral("müzik")},
                                               {QStringLiteral("drums"), QStringLiteral("davul")},
                                               {QStringLiteral("bass"), QStringLiteral("bas")},
                                               {QStringLiteral("other"), QStringLiteral("diğer")}};
        // The vocals first: "Göster" opens the first one
        QStringList made = stems.entryList({QStringLiteral("*.wav")}, QDir::Files);
        if (made.removeOne(QStringLiteral("vocals.wav"))) {
            made.prepend(QStringLiteral("vocals.wav"));
        }
        QStringList parts;
        for (const QString &file : std::as_const(made)) {
            const QString stem = QFileInfo(file).completeBaseName();
            QString label = labels.value(stem, stem);
            const QString target = freePath(targetDir, base + QLatin1Char('-') + names.value(stem, stem), QStringLiteral(".wav"), &label);
            if (QFile::copy(stems.absoluteFilePath(file), target)) {
                results.append({target, named(label)});
                parts << label;
            }
        }
        done = QStringLiteral("%1: %2 (%3)").arg(m_mode == TwoStems ? QStringLiteral("Vokal ve müzik ayrıldı") : QStringLiteral("4 parçaya ayrıldı"), clipName,
                                               parts.join(QStringLiteral(", ")));
        if (results.isEmpty()) {
            fail(QStringLiteral("AI ses: Demucs dosya üretmedi."));
            return;
        }
    } else {
        const QString script = tmp.filePath(QStringLiteral("transcribe.py"));
        QFile scriptFile(script);
        if (!scriptFile.open(QIODevice::WriteOnly) || scriptFile.write(s_whisperScript) < 0) {
            fail(QStringLiteral("AI ses: betik yazılamadı."));
            return;
        }
        scriptFile.close();
        KConfigGroup group(KSharedConfig::openConfig(), QStringLiteral("Fork"));
        const QString model = group.readEntry("aiWhisperModel", QStringLiteral("large-v3-turbo"));
        const QString made = tmp.filePath(QStringLiteral("out.srt"));
        if (!runProcess(scripts + QStringLiteral("python.exe"), {script, wav, made, model}, 8, 98) || !QFileInfo::exists(made)) {
            fail(QStringLiteral("AI ses: Whisper başarısız oldu."));
            return;
        }
        const QString target = freePath(targetDir, base, QStringLiteral(".srt"));
        if (!QFile::copy(made, target)) {
            fail(QStringLiteral("AI ses: altyazı dosyası yazılamadı: %1").arg(QDir::toNativeSeparators(target)));
            return;
        }
        setProgress(100);
        // Offer it to the timeline through the stock import dialog (offset, track, encoding)
        QMetaObject::invokeMethod(
            pCore.get(),
            [target, clipName]() {
                pCore->displayMessage(QStringLiteral("AI ses: altyazı çıkarıldı."), OperationCompletedMessage, 100);
                Q_EMIT pCore->displayBinMessage(QStringLiteral("Altyazı çıkarıldı: %1 (altyazı)<br/><small>%2</small>").arg(clipName.toHtmlEscaped(), QDir::toNativeSeparators(target).toHtmlEscaped()),
                                                int(KMessageWidget::Positive), {}, true);
                if (pCore->window() && pCore->window()->getCurrentTimeline()) {
                    pCore->window()->getCurrentTimeline()->controller()->importSubtitle(target);
                }
            },
            Qt::QueuedConnection);
        return;
    }
    setProgress(100);
    if (results.isEmpty()) {
        fail(QStringLiteral("AI ses: sonuç dosyası yazılamadı."));
        return;
    }
    // 3. Into the bin, next to the source clip, and the message with its buttons.
    // "Replace in the timeline" only where one result stands for the whole clip: not for stems, not for a zone.
    const bool offerReplace = results.size() == 1 && m_inPoint < 0 && (m_mode == Denoise || m_mode == Declick || m_mode == Loudness);
    const QString finished = QStringLiteral("AI ses: %1").arg(done.left(done.indexOf(QLatin1Char(':'))).toLower());
    QMetaObject::invokeMethod(
        pCore.get(),
        [clipId, folderId, results, done, finished, offerReplace]() {
            pCore->displayMessage(finished + QLatin1Char('.'), OperationCompletedMessage, 100);
            addResults(clipId, folderId, results, done.toHtmlEscaped(), offerReplace);
        },
        Qt::QueuedConnection);
}
