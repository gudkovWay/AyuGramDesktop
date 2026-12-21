#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QJsonObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <optional>
#include <vector>

namespace Ayu::Omp {

enum class CommandKind { None, Ask, Stop, Status, New };
struct Command {
	CommandKind kind = CommandKind::None;
	QString prompt;
};
[[nodiscard]] Command ParseCommand(const QString &text);
[[nodiscard]] QStringList SplitText(const QString &text, int limit = 3500);

class Frames final {
public:
	[[nodiscard]] std::vector<QJsonObject> append(const QByteArray &bytes);
	[[nodiscard]] bool failed() const;
private:
	QByteArray _pending;
	bool _failed = false;
};

} // namespace Ayu::Omp
