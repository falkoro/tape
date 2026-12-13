#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>

// Blocking ffmpeg helpers, for worker threads and the commands.

// ffmpeg's input arguments for a file, or for Tape's raw float cache.
QStringList fileInput(const QString &path);
QStringList cacheInput(const QString &path, int rate, int channels);
// The arguments that decode a file's first audio stream to raw floats on stdout.
QStringList decodeArgs(const QString &path);

// Runs ffmpeg with `args`. `seconds` reports how far it has got (from
// -progress); `cancel` kills it. Returns the exit code, -1 if it crashed or was
// cancelled, -2 if it could not start; `errors` gets what it wrote to stderr.
int runFfmpeg(const QStringList &args, QByteArray *errors = nullptr,
              const std::function<void(double seconds)> &seconds = {}, const std::atomic<bool> *cancel = nullptr);

// The level of the quietest tenth of 50 ms windows, in dBFS: the recording's
// noise floor, which the noise reduction starts from.
double noiseFloorDb(const QStringList &input, const std::atomic<bool> *cancel = nullptr);

// Noise reduction tuned to the measured floor, and a low cut at 80 Hz.
QString cleanChain(double noiseFloor);
// The JSON block loudnorm prints with print_format=json, from ffmpeg's stderr.
QJsonObject loudnormJson(const QByteArray &errors);
