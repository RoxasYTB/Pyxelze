#include "ProgressDialog.h"
#include "ThemeManager.h"
#include "core/ProcessHelper.h"
#include "core/RoxRunner.h"
#include "core/Logger.h"
#include "localization/Localization.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QApplication>
#include <atomic>

static QString progressStepText(const QString& step) {
    if (step.isEmpty()) return {};
    return L::get(QStringLiteral("progress.step.%1").arg(step));
}

static void parseProgressLine(const QString& line, ProgressDialog& dlg) {
    if (!line.startsWith(QStringLiteral("PROGRESS:"))) return;

    const auto parts = line.mid(9).split(':');
    if (parts.size() < 2) return;

    const auto current = parts[0].toLongLong();
    const auto total = parts[1].toLongLong();
    const auto step = parts.size() >= 3 ? parts[2].trimmed() : QString();
    dlg.setProgressState(current, total, step);
}

ProgressDialog::ProgressDialog(QWidget* parent, const QString& title, const QString& message)
    : QDialog(parent), m_message(message) {
    setWindowTitle(title);
    setFixedSize(480, 190);
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
    ThemeManager::applyToWidget(this);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(15, 15, 15, 15);
    layout->setSpacing(8);

    m_label = new QLabel(message);
    m_label->setWordWrap(true);
    layout->addWidget(m_label);

    m_stepLabel = new QLabel;
    m_stepLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 9pt;").arg(ThemeManager::dimText().name()));
    layout->addWidget(m_stepLabel);

    m_bar = new QProgressBar;
    m_bar->setRange(0, 100);
    m_bar->setValue(0);
    m_bar->setTextVisible(true);
    m_bar->setFormat(QStringLiteral("%p%"));
    m_bar->setFixedHeight(24);
    applyProgressStyle();
    layout->addWidget(m_bar);

    auto* timeLayout = new QHBoxLayout;
    m_elapsedLabel = new QLabel(L::get("progress.elapsed").replace(QStringLiteral("{0}"), QStringLiteral("0:00")));
    m_etaLabel = new QLabel;
    timeLayout->addWidget(m_elapsedLabel);
    timeLayout->addStretch();
    timeLayout->addWidget(m_etaLabel);
    layout->addLayout(timeLayout);

    auto* btnCancel = new QPushButton(L::get("process.cancel"));
    layout->addWidget(btnCancel, 0, Qt::AlignRight);
    connect(btnCancel, &QPushButton::clicked, this, [this]{
        m_cancelled = true;
        emit cancelRequested();
    });

    connect(&m_elapsedTimer, &QTimer::timeout, this, &ProgressDialog::updateElapsed);
    setProgressState(0, 100, {});
}

void ProgressDialog::applyProgressStyle() {
    m_bar->setStyleSheet(QStringLiteral(
        "QProgressBar {"
        "  border: 1px solid #555;"
        "  border-radius: 4px;"
        "  text-align: center;"
        "  font-weight: bold;"
        "  color: white;"
        "}"
        "QProgressBar::chunk {"
        "  background: qlineargradient(x1:0,y1:0,x2:1,y2:0,"
        "    stop:0 #2ecc71, stop:1 #27ae60);"
        "  border-radius: 3px;"
        "}"
    ));
}

void ProgressDialog::updateElapsed() {
    auto elapsed = m_clock.elapsed();
    m_elapsedLabel->setText(L::get("progress.elapsed").replace(QStringLiteral("{0}"), formatDuration(elapsed)));

    if (m_progressCurrent > 0 && m_progressTotal > 0 && m_progressCurrent < m_progressTotal) {
        const auto remainingUnits = m_progressTotal - m_progressCurrent;
        auto etaMs = static_cast<qint64>((elapsed * remainingUnits) / static_cast<double>(m_progressCurrent));
        m_etaLabel->setText(L::get("progress.remaining").replace(QStringLiteral("{0}"), formatDuration(etaMs)));
    } else {
        m_etaLabel->clear();
    }
}

void ProgressDialog::setProgressState(qint64 current, qint64 total, const QString& step) {
    m_progressCurrent = qMax<qint64>(0, current);
    m_progressTotal = total > 0 ? total : 100;
    const auto percent = static_cast<int>(
        (static_cast<double>(m_progressCurrent) * 100.0)
        / static_cast<double>(m_progressTotal));
    m_realPercent = qBound(0, percent, 100);
    m_bar->setValue(m_realPercent);
    updateElapsed();
    if (step == m_step) return;
    m_step = step;
    const auto translated = progressStepText(step);
    if (translated.isEmpty()) {
        m_stepLabel->clear();
        m_label->setText(m_message);
        return;
    }
    m_stepLabel->setText(L::get("progress.currentStep").replace(QStringLiteral("{0}"), translated));
}

QString ProgressDialog::formatDuration(qint64 ms) {
    auto totalSec = ms / 1000;
    auto min = totalSec / 60;
    auto sec = totalSec % 60;
    if (min > 0)
        return QStringLiteral("%1:%2").arg(min).arg(sec, 2, 10, QLatin1Char('0'));
    return QStringLiteral("0:%1").arg(sec, 2, 10, QLatin1Char('0'));
}

ProcessResult ProgressDialog::runRoxWithProgress(QWidget* parent, const QString& title, const QString& message, const QStringList& args) {
    ProgressDialog dlg(parent, title, message);
    // Modal: the old non-modal dialog + processEvents() loop let the user
    // start a second operation (or close the main window) while this one
    // was still running on the same archive.
    dlg.setModal(true);
    dlg.show();
    QApplication::processEvents();

    if (RoxRunner::roxPath().isEmpty()) {
        ProcessResult result;
        result.failedToStart = true;
        result.stdErr = QStringLiteral("roxify_native not found");
        return result;
    }

    dlg.m_clock.start();
    dlg.m_elapsedTimer.start(250);

    std::atomic<bool> cancelFlag{false};
    QObject::connect(&dlg, &ProgressDialog::cancelRequested, &dlg,
                     [&cancelFlag] { cancelFlag.store(true); });

    ProcessOptions options;
    options.timeoutMs = 1800000; // 30 min, as before
    options.cancelFlag = &cancelFlag;
    options.excludeUserInput = false; // modal dialog needs its Cancel button
    // Progress lines are parsed as they stream in. The full output is kept
    // by the runner: the old implementation consumed lines out of its only
    // buffer, so the returned stdout/stderr had lost everything except the
    // last partial line — which broke passphrase-error detection and error
    // reporting for every operation run through this dialog.
    options.onStdoutLine = [&dlg](const QString& line) { parseProgressLine(line, dlg); };
    options.onStderrLine = [&dlg](const QString& line) { parseProgressLine(line, dlg); };

    auto result = ProcessHelper::runRox(args, options);

    dlg.m_elapsedTimer.stop();
    if (result.succeeded())
        dlg.setProgressState(100, 100, QStringLiteral("done"));
    dlg.close();

    // Keep the historical contract: PROGRESS: lines are UI plumbing, not
    // part of the result handed to callers.
    auto stripProgress = [](const QString& text) {
        QStringList kept;
        for (const auto& line : text.split('\n')) {
            if (!line.trimmed().startsWith(QStringLiteral("PROGRESS:")))
                kept.append(line);
        }
        return kept.join('\n').trimmed();
    };
    result.stdOut = stripProgress(result.stdOut);
    result.stdErr = stripProgress(result.stdErr);
    if (result.cancelled && result.stdErr.isEmpty())
        result.stdErr = QStringLiteral("Cancelled");
    if (result.timedOut && result.stdErr.isEmpty())
        result.stdErr = QStringLiteral("Timeout");
    return result;
}
