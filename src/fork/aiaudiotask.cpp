/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)

    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "aiaudiotask.h"

#include "bin/bin.h"
#include "bin/projectclip.h"
#include "bin/projectfolder.h"
#include "bin/projectitemmodel.h"
#include "core.h"
#include "kdenlivesettings.h"
#include "mainwindow.h"
#include "timeline2/view/timelinecontroller.h"
#include "timeline2/view/timelinewidget.h"

#include <KConfigGroup>
#include <KMessageWidget>
#include <KSharedConfig>

#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMutex>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>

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
        break;
    case TwoStems:
        m_description = QStringLiteral("AI ses: vokal / müzik ayırma");
        break;
    case FourStems:
        m_description = QStringLiteral("AI ses: 4 parçaya ayırma");
        break;
    case Subtitles:
        m_description = QStringLiteral("AI ses: altyazı");
        break;
    case Declick:
        m_description = QStringLiteral("AI ses: tık ve nefes azaltma");
        break;
    case Loudness:
        m_description = QStringLiteral("AI ses: ses seviyesi %1 LUFS").arg(target);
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

void AiAudioTask::setProgress(int value)
{
    value = qBound(0, value, 100);
    if (value != m_progress) {
        m_progress = value;
        if (m_clipPointer) {
            QMetaObject::invokeMethod(m_clipPointer, "updateJobProgress");
        }
    }
}

void AiAudioTask::fail(const QString &message)
{
    if (m_isCanceled) {
        return;
    }
    QMetaObject::invokeMethod(pCore.get(), "displayBinLogMessage", Qt::QueuedConnection, Q_ARG(QString, message), Q_ARG(int, int(KMessageWidget::Warning)),
                              Q_ARG(QString, m_log.right(6000)));
}

bool AiAudioTask::runProcess(const QString &program, const QStringList &args, int from, int to, double durationSeconds)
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
            setProgress(from + (to - from) * qMin(value, 100) / 100);
        }
    };
    while (!process.waitForFinished(250)) {
        if (process.state() == QProcess::NotRunning) {
            break;
        }
        readOutput();
        if (m_isCanceled) {
            process.kill();
            process.waitForFinished(5000);
            return false;
        }
    }
    readOutput();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

// A path that does not exist yet: base.ext, then base-2.ext, base-3.ext…
static QString freePath(const QDir &dir, const QString &base, const QString &extension)
{
    QString path = dir.absoluteFilePath(base + extension);
    for (int index = 2; QFileInfo::exists(path); index++) {
        path = dir.absoluteFilePath(QStringLiteral("%1-%2%3").arg(base).arg(index).arg(extension));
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
    m_running = true;
    auto binClip = pCore->projectItemModel()->getClipByBinID(QString::number(m_owner.itemId));
    if (!binClip) {
        return;
    }
    m_clipPointer = binClip.get();
    const QString source = binClip->url();
    const QString folderId = binClip->parent()->clipId();
    const QString clipId = QString::number(m_owner.itemId);
    const double fps = pCore->getCurrentFps();
    double duration = binClip->duration().seconds();
    binClip.reset();
    if (!QFileInfo::exists(source)) {
        fail(QStringLiteral("AI ses: bu klibin dosyası yok."));
        return;
    }
    // Wait for the GPU
    while (!s_gpuMutex.tryLock(300)) {
        if (m_isCanceled) {
            return;
        }
    }
    struct Unlock
    {
        ~Unlock() { s_gpuMutex.unlock(); }
    } unlock;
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
    QStringList results;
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
        if (!runProcess(scripts + QStringLiteral("deepFilter.exe"), {source, QStringLiteral("-o"), outDir}, 10, 98)) {
            fail(QStringLiteral("AI ses: DeepFilterNet başarısız oldu."));
            return;
        }
        const QStringList made = QDir(outDir).entryList({QStringLiteral("*.wav")}, QDir::Files);
        if (made.isEmpty()) {
            fail(QStringLiteral("AI ses: DeepFilterNet dosya üretmedi."));
            return;
        }
        const QString target = freePath(targetDir, base + QStringLiteral("-temiz"), QStringLiteral(".wav"));
        if (QFile::copy(QDir(outDir).absoluteFilePath(made.first()), target)) {
            results << target;
        }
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
        const QString target = freePath(targetDir, base + QStringLiteral("-tiksiz"), QStringLiteral(".wav"));
        if (QFile::copy(made, target)) {
            results << target;
        }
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
        const QString target = freePath(targetDir, QStringLiteral("%1-lufs%2").arg(base).arg(-m_target), QStringLiteral(".wav"));
        if (QFile::copy(made, target)) {
            results << target;
        }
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
        const QStringList made = stems.entryList({QStringLiteral("*.wav")}, QDir::Files);
        for (const QString &file : made) {
            const QString stem = QFileInfo(file).completeBaseName();
            const QString target = freePath(targetDir, base + QLatin1Char('-') + names.value(stem, stem), QStringLiteral(".wav"));
            if (QFile::copy(stems.absoluteFilePath(file), target)) {
                results << target;
            }
        }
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
            [target]() {
                pCore->displayBinMessage(QStringLiteral("AI ses: altyazı yazıldı: %1").arg(QDir::toNativeSeparators(target)), int(KMessageWidget::Information));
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
    // 3. Into the bin, next to the source clip (an undoable bin operation)
    for (const QString &path : std::as_const(results)) {
        QMetaObject::invokeMethod(pCore->bin(), "addProjectClipInFolder", Qt::QueuedConnection, Q_ARG(QString, path), Q_ARG(QString, clipId),
                                  Q_ARG(QString, folderId), Q_ARG(QString, QStringLiteral("aiaudio")));
    }
}
