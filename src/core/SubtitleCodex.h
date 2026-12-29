#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace SubtitleCodex {
inline constexpr auto model = "gpt-6.3-astra";

// A fresh, noninteractive Codex thread per request. Web research and local
// attachments are mutually exclusive. The result must match the supplied schema.
QJsonObject ask(const QString &workDir, bool research, const QString &instructions,
                const QJsonArray &input, const QJsonObject &schema, QString *error);
}
