/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)

    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#pragma once

#include "jobs/abstracttask.h"

#include <QString>

class QAction;
class QProcess;

/** @brief Fork: runs one of our AI audio tools on a bin clip.
 *
 * The tools are not bundled. They live in a Python venv outside Kdenlive
 * (DeepFilterNet, Demucs, faster-whisper) and are started as external
 * programs. Click removal and loudness are plain ffmpeg filters. The audio of the clip is first written to a temporary wav with
 * ffmpeg; the result is put next to the source file and added to the bin.
 */
class AiAudioTask : public AbstractTask
{
public:
    enum Mode { Denoise, TwoStems, FourStems, Subtitles, Declick, Loudness };

    /** @param target only for Loudness: the integrated loudness to reach, in LUFS (-14, -16, -23). */
    AiAudioTask(const ObjectId &owner, Mode mode, int target, int in, int out, QObject *object);
    /** @brief Starts a job for every clip selected in the bin. */
    static void start(Mode mode, int target = 0);
    /** @brief Starts a job for one bin clip, selected or not (the command port). An empty string, or why it cannot start. */
    static QString startFor(int clipId, Mode mode, int target = 0);
    /** @brief The "AI ses" submenu, as an action for the bin's clip job list. */
    static QAction *menuAction(QObject *parent);
    /** @brief The venv folder: env KDENLIVE_AI_VENV, else [Fork] aiAudioVenv in kdenlive-forkrc, else our default. */
    static QString venvPath();

protected:
    void run() override;

private:
    Mode m_mode;
    int m_target;
    int m_inPoint;
    int m_outPoint;
    QObject *m_clipPointer{nullptr};
    QString m_log;
    /** @brief What the job is doing, for the status bar: "gürültü temizleniyor". */
    QString m_doing;

    /** @brief Runs a program to its end. Progress read from its output is mapped to from..to.
     *  @param durationSeconds the length of the audio, for ffmpeg's "time=" lines
     *  @param estimateSeconds for a tool that prints no progress: the time it usually takes. The bar then
     *  moves by the clock (and never reaches the end), and the status bar shows no percent. */
    bool runProcess(const QString &program, const QStringList &args, int from, int to, double durationSeconds = 0, double estimateSeconds = 0);
    /** @param estimated the value comes from the clock, not from the tool */
    void setProgress(int value, bool estimated = false);
    /** @brief The job ended without a result: an error in the bin with the tool's last lines, or "cancelled". */
    void fail(const QString &message);
};
