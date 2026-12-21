#include "ayu/features/omp_protocol.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonParseError>
#include <algorithm>

namespace Ayu::Omp {

Command ParseCommand(const QString &text) {
	const auto trimmed = QStringView(text).trimmed();
	const auto space = std::find_if(trimmed.begin(), trimmed.end(), [](QChar ch) {
		return ch.isSpace();
	});
	const auto length = int(space - trimmed.begin());
	const auto word = trimmed.first(length);
	const auto prompt = trimmed.sliced(length).trimmed();
	if (word == u".cdx") return { CommandKind::Ask, prompt.toString() };
	if (word == u".cdxnew") return { CommandKind::New, prompt.toString() };
	if (word == u".cdxstop" && prompt.isEmpty()) return { CommandKind::Stop, {} };
	if (word == u".cdxstatus" && prompt.isEmpty()) return { CommandKind::Status, {} };
	return {};
}

QStringList SplitText(const QString &text, int limit) {
	auto result = QStringList();
	if (limit < 2 || text.isEmpty()) return result;
	result.reserve(1 + text.size() / (limit - 1));
	for (auto offset = 0; offset < text.size();) {
		auto end = std::min(qsizetype(offset + limit), text.size());
		if (end < text.size() && text.at(end - 1).isHighSurrogate()
				&& text.at(end).isLowSurrogate()) --end;
		result.push_back(text.mid(offset, end - offset));
		offset = int(end);
	}
	return result;
}

std::vector<QJsonObject> Frames::append(const QByteArray &bytes) {
	constexpr auto kMaxFrame = 8 * 1024 * 1024;
	auto result = std::vector<QJsonObject>();
	if (_failed) return result;
	_pending.append(bytes);
	while (true) {
		const auto end = _pending.indexOf('\n');
		if (end < 0) break;
		if (end > kMaxFrame) { _failed = true; _pending.clear(); return {}; }
		auto error = QJsonParseError();
		const auto document = QJsonDocument::fromJson(_pending.left(end), &error);
		_pending.remove(0, end + 1);
		if (error.error != QJsonParseError::NoError || !document.isObject()) {
			_failed = true;
			_pending.clear();
			return {};
		}
		result.push_back(document.object());
	}
	if (_pending.size() > kMaxFrame) { _failed = true; _pending.clear(); return {}; }
	return result;
}

bool Frames::failed() const { return _failed; }

} // namespace Ayu::Omp
