// This is the source code of freshGram.
#include "ayu/data/fresh_migration_v4.h"

#include "ayu/data/fresh_sqlite_metadata.h"
#include "ayu/data/message_rows.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <array>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace FreshMigrationV4 {
namespace {

using Clock = std::chrono::steady_clock;

[[nodiscard]] std::string Quote(const std::string &name) {
	auto result = std::string("\"");
	for (const auto ch : name) {
		result += (ch == '"') ? "\"\"" : std::string(1, ch);
	}
	return result + '"';
}

class Statement
{
public:
	Statement(sqlite3 *db, const std::string &sql) {
		_code = sqlite3_prepare_v2(db, sql.c_str(), -1, &_statement, nullptr);
		if (_code != SQLITE_OK) {
			_error = sqlite3_errmsg(db);
		}
	}
	~Statement() {
		sqlite3_finalize(_statement);
	}
	Statement(const Statement &) = delete;
	Statement &operator=(const Statement &) = delete;

	[[nodiscard]] bool ok() const {
		return _code == SQLITE_OK;
	}
	[[nodiscard]] const std::string &error() const {
		return _error;
	}
	[[nodiscard]] sqlite3_stmt *get() const {
		return _statement;
	}

private:
	sqlite3_stmt *_statement = nullptr;
	int _code = SQLITE_OK;
	std::string _error;
};

[[nodiscard]] bool Exec(sqlite3 *db, const std::string &sql, std::string &error) {
	char *message = nullptr;
	if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &message) != SQLITE_OK) {
		error = message ? message : sqlite3_errmsg(db);
		sqlite3_free(message);
		return false;
	}
	return true;
}

[[nodiscard]] long long Scalar(sqlite3 *db, const std::string &sql, std::string &error) {
	const auto statement = Statement(db, sql);
	if (!statement.ok()) {
		error = statement.error();
		return -1;
	}
	auto code = sqlite3_step(statement.get());
	if (code != SQLITE_ROW) {
		error = "Could not read scalar query (SQLite "
			+ std::to_string(code) + "): " + sqlite3_errmsg(db);
		return -1;
	}
	const auto result = sqlite3_column_int64(statement.get(), 0);
	code = sqlite3_step(statement.get());
	if (code != SQLITE_DONE) {
		error = "Could not finish scalar query (SQLite "
			+ std::to_string(code) + "): " + sqlite3_errmsg(db);
		return -1;
	}
	return result;
}

[[nodiscard]] bool TableExists(
		sqlite3 *db,
		const std::string &schema,
		const std::string &name,
		bool &exists,
		std::string &error) {
	const auto result = FreshSqliteMetadata::TableExists(db, schema, name);
	if (!result.ok()) {
		error = result.error;
		return false;
	}
	exists = result.value;
	return true;
}

struct Envelope {
	std::vector<unsigned char> bytes;
	bool present = false;
	bool supported = true;
};

constexpr auto kFgvHeaderSize = size_t(4 + 12 + 16);

[[nodiscard]] bool HasFgvMagic(
		const unsigned char *data,
		std::size_t size) {
	return data
		&& size >= 4
		&& (!std::memcmp(data, "FGV1", 4)
			|| !std::memcmp(data, "FGV2", 4));
}

[[nodiscard]] int Base64Value(unsigned char ch) {
	if (ch >= 'A' && ch <= 'Z') {
		return int(ch - 'A');
	} else if (ch >= 'a' && ch <= 'z') {
		return int(ch - 'a') + 26;
	} else if (ch >= '0' && ch <= '9') {
		return int(ch - '0') + 52;
	} else if (ch == '+') {
		return 62;
	} else if (ch == '/') {
		return 63;
	}
	return -1;
}

[[nodiscard]] bool HasBase64FgvMagic(
		const unsigned char *data,
		std::size_t size) {
	if (!data || size < 6) {
		return false;
	}
	auto decoded = std::array<unsigned char, 4>();
	auto values = std::array<int, 6>();
	for (auto i = size_t(); i != values.size(); ++i) {
		values[i] = Base64Value(data[i]);
		if (values[i] < 0) {
			return false;
		}
	}
	decoded[0] = static_cast<unsigned char>(
		(values[0] << 2) | (values[1] >> 4));
	decoded[1] = static_cast<unsigned char>(
		(values[1] << 4) | (values[2] >> 2));
	decoded[2] = static_cast<unsigned char>(
		(values[2] << 6) | values[3]);
	decoded[3] = static_cast<unsigned char>(
		(values[4] << 2) | (values[5] >> 4));
	return HasFgvMagic(decoded.data(), decoded.size());
}

[[nodiscard]] bool DecodeBase64(
		const unsigned char *data,
		std::size_t size,
		std::vector<unsigned char> &decoded) {
	if (!data || size % 4) {
		return false;
	}
	decoded.clear();
	decoded.reserve((size / 4) * 3);
	for (auto offset = size_t(); offset < size; offset += 4) {
		const auto last = (offset + 4 == size);
		const auto first = Base64Value(data[offset]);
		const auto second = Base64Value(data[offset + 1]);
		const auto third = (data[offset + 2] == '=')
			? -1
			: Base64Value(data[offset + 2]);
		const auto fourth = (data[offset + 3] == '=')
			? -1
			: Base64Value(data[offset + 3]);
		if (first < 0 || second < 0) {
			return false;
		} else if (third < 0) {
			if (!last
				|| data[offset + 2] != '='
				|| data[offset + 3] != '='
				|| (second & 15)) {
				return false;
			}
			decoded.push_back(static_cast<unsigned char>(
				(first << 2) | (second >> 4)));
		} else if (fourth < 0) {
			if (!last
				|| data[offset + 3] != '='
				|| (third & 3)) {
				return false;
			}
			decoded.push_back(static_cast<unsigned char>(
				(first << 2) | (second >> 4)));
			decoded.push_back(static_cast<unsigned char>(
				(second << 4) | (third >> 2)));
		} else {
			decoded.push_back(static_cast<unsigned char>(
				(first << 2) | (second >> 4)));
			decoded.push_back(static_cast<unsigned char>(
				(second << 4) | (third >> 2)));
			decoded.push_back(static_cast<unsigned char>(
				(third << 6) | fourth));
		}
	}
	return true;
}

[[nodiscard]] Envelope ReadEnvelope(
		const unsigned char *data,
		std::size_t size,
		bool text) {
	auto result = Envelope();
	if (!data) {
		return result;
	}
	if (!text) {
		if (HasFgvMagic(data, size)) {
			result.bytes.assign(data, data + size);
			result.present = true;
		}
		return result;
	}
	// The audited historical message writer uses ayu1: + Base64(FGV). There is
	// no matching writer for ayu2: in the repository history; keep such values
	// fail-closed instead of guessing their format or AAD.
	const auto hasAyu1Prefix = (size >= 5)
		&& !std::memcmp(data, "ayu1:", 5);
	const auto hasAyu2Prefix = (size >= 5)
		&& !std::memcmp(data, "ayu2:", 5);
	if (!hasAyu1Prefix && !hasAyu2Prefix) {
		return result;
	}
	// Short prefix-like strings are ambiguous user text. The historical
	// envelope has a 32-byte header and therefore at least 44 base64 bytes.
	// For a full-size marker, malformed base64 is corruption, not plaintext.
	if (size < 5 + 44) {
		return result;
	}
	result.present = true;
	result.supported = hasAyu1Prefix;
	if (!HasBase64FgvMagic(data + 5, size - 5)) {
		return result;
	}
	auto decoded = std::vector<unsigned char>();
	if (!DecodeBase64(data + 5, size - 5, decoded)
		|| decoded.size() < kFgvHeaderSize
		|| !HasFgvMagic(decoded.data(), decoded.size())) {
		return result;
	}
	result.bytes = std::move(decoded);
	return result;
}

[[nodiscard]] bool TryOpenEnvelope(
		const Envelope &envelope,
		const std::string &context,
		FreshMigrationV4::OpenEnvelope openEnvelope,
		std::vector<unsigned char> &plain) {
	return envelope.present
		&& envelope.supported
		&& openEnvelope
		&& openEnvelope(
			envelope.bytes.data(),
			envelope.bytes.size(),
			context,
			plain);
}

[[nodiscard]] std::string MessageContext(
		const std::string &table,
		sqlite3_int64 userId,
		sqlite3_int64 dialogId,
		sqlite3_int64 messageId,
		const std::string &field) {
	return "ayu-row-v1:" + table
		+ ":" + std::to_string(userId)
		+ ":" + std::to_string(dialogId)
		+ ":" + std::to_string(messageId)
		+ ":" + field;
}

[[nodiscard]] std::string SecretChatContext(
		sqlite3_int64 userId,
		sqlite3_int64 chatId) {
	return "chat:" + std::to_string(userId)
		+ ":" + std::to_string(chatId);
}

[[nodiscard]] std::string SecretMessageContext(
		sqlite3_int64 userId,
		sqlite3_int64 chatId,
		sqlite3_int64 randomId) {
	return "msg:" + std::to_string(userId)
		+ ":" + std::to_string(chatId)
		+ ":" + std::to_string(randomId);
}

class Columns
{
public:
	Columns(
		sqlite3 *db,
		const std::string &schema,
		const std::string &table,
		const std::string &prefix = std::string())
	: _prefix(prefix) {
		const auto result = FreshSqliteMetadata::ColumnsOf(db, schema, table);
		if (!result.ok()) {
			_error = result.error;
			return;
		} else if (!result.value) {
			_error = "Table metadata was requested for missing table "
				+ schema + "." + table + ".";
			return;
		}
		for (const auto &column : *result.value) {
			_names.insert(column.name);
		}
	}

	[[nodiscard]] bool ok() const {
		return _error.empty();
	}
	[[nodiscard]] const std::string &error() const {
		return _error;
	}
	[[nodiscard]] bool has(const std::string &name) const {
		return _names.contains(name);
	}
	[[nodiscard]] std::string number(const std::string &name) const {
		return has(name) ? "COALESCE(" + _prefix + Quote(name) + ", 0)" : "0";
	}
	[[nodiscard]] std::string text(const std::string &name) const {
		return has(name) ? "COALESCE(" + _prefix + Quote(name) + ", '')" : "''";
	}
	[[nodiscard]] std::string blob(const std::string &name) const {
		return has(name) ? "COALESCE(" + _prefix + Quote(name) + ", X'')" : "X''";
	}
	[[nodiscard]] std::string openText(
			const std::string &table,
			const std::string &field) const {
		return has(field)
			? "fresh_open_text('" + table + "', "
				+ number("userId") + ", "
				+ number("dialogId") + ", "
				+ number("messageId") + ", '"
				+ field + "', " + text(field) + ")"
			: "''";
	}
	[[nodiscard]] std::string openBlob(
			const std::string &table,
			const std::string &field) const {
		return has(field)
			? "fresh_open_blob('" + table + "', "
				+ number("userId") + ", "
				+ number("dialogId") + ", "
				+ number("messageId") + ", '"
				+ field + "', " + blob(field) + ")"
			: "X''";
	}

private:
	std::string _prefix;
	std::set<std::string> _names;
	std::string _error;
};

[[nodiscard]] bool CheckMessageEnvelopes(
		sqlite3 *db,
	const std::string &schema,
		const std::string &table,
		FreshMigrationV4::OpenEnvelope openEnvelope,
		std::string &error) {
	const auto c = Columns(db, schema, table, "r.");
	if (!c.ok()) {
		error = c.error();
		return false;
	}
	auto fields = std::vector<std::pair<std::string, bool>>();
	// This is the exact field set from the historical message SealRow writer.
	for (const auto &field : {
			std::pair("text", true),
			std::pair("mediaPath", true),
			std::pair("postAuthor", true),
			std::pair("fwdName", true),
			std::pair("fwdPostAuthor", true),
			std::pair("hqThumbPath", true),
			std::pair("mimeType", true),
			std::pair("textEntities", false),
			std::pair("documentSerialized", false),
			std::pair("replySerialized", false),
			std::pair("replyMarkupSerialized", false),
			std::pair("thumbsSerialized", false),
			std::pair("documentAttributesSerialized", false),
		}) {
		if (c.has(field.first)) {
			fields.emplace_back(field.first, field.second);
		}
	}
	if (fields.empty()) {
		return true;
	}
	auto select = "SELECT " + c.number("userId")
		+ ", " + c.number("dialogId")
		+ ", " + c.number("messageId");
	for (const auto &[column, text] : fields) {
		select += ", r." + Quote(column);
	}
	select += " FROM " + schema + "." + Quote(table) + " r";
	const auto query = Statement(db, select);
	if (!query.ok()) {
		error = query.error();
		return false;
	}
	auto code = SQLITE_OK;
	while ((code = sqlite3_step(query.get())) == SQLITE_ROW) {
		for (auto i = size_t(); i != fields.size(); ++i) {
			const auto &[column, text] = fields[i];
			const auto index = int(i) + 3;
			const auto type = sqlite3_column_type(query.get(), index);
			if (type != (text ? SQLITE_TEXT : SQLITE_BLOB)) {
				if (type == SQLITE_TEXT || type == SQLITE_BLOB) {
					const auto size = sqlite3_column_bytes(query.get(), index);
					const auto data = (type == SQLITE_TEXT)
						? sqlite3_column_text(query.get(), index)
						: static_cast<const unsigned char*>(
							sqlite3_column_blob(query.get(), index));
					auto envelope = ReadEnvelope(
						data,
						size_t(size),
						type == SQLITE_TEXT);
					if (!envelope.present) {
						envelope = ReadEnvelope(
							data,
							size_t(size),
							type != SQLITE_TEXT);
					}
					if (envelope.present) {
						error = "Legacy FGV envelope has an unexpected storage type in "
							+ schema + "." + table + "." + column
							+ "; refusing migration before copying data";
						return false;
					}
				}
				continue;
			}
			const auto size = sqlite3_column_bytes(query.get(), index);
			const auto data = text
				? sqlite3_column_text(query.get(), index)
				: static_cast<const unsigned char*>(
					sqlite3_column_blob(query.get(), index));
			const auto envelope = ReadEnvelope(data, size_t(size), text);
			if (!envelope.present) {
				continue;
			}
			if (!envelope.supported) {
				error = "Unsupported legacy FGV text prefix in "
					+ schema + "." + table + "." + column
					+ "; refusing migration before copying data";
				return false;
			}
			const auto context = MessageContext(
				table,
				sqlite3_column_int64(query.get(), 0),
				sqlite3_column_int64(query.get(), 1),
				sqlite3_column_int64(query.get(), 2),
				column);
			auto plain = std::vector<unsigned char>();
			if (!TryOpenEnvelope(envelope, context, openEnvelope, plain)) {
				error = "Cannot authenticate legacy FGV envelope in "
					+ schema + "." + table + "." + column
					+ "; refusing migration before copying data";
				return false;
			}
		}
	}
	if (code != SQLITE_DONE) {
		error = sqlite3_errmsg(db);
		return false;
	}
	return true;
}

struct EnvelopeFunctions {
	FreshMigrationV4::OpenEnvelope open = nullptr;
};

void OpenSqliteValue(
		sqlite3_context *context,
		int count,
		sqlite3_value **values,
		bool text) {
	if (count != 6) {
		sqlite3_result_error(context, "invalid FGV migration function call", -1);
		return;
	}
	const auto type = sqlite3_value_type(values[5]);
	if (type != (text ? SQLITE_TEXT : SQLITE_BLOB)) {
		sqlite3_result_value(context, values[5]);
		return;
	}
	const auto size = sqlite3_value_bytes(values[5]);
	const auto data = text
		? sqlite3_value_text(values[5])
		: static_cast<const unsigned char*>(
			sqlite3_value_blob(values[5]));
	const auto envelope = ReadEnvelope(data, size_t(size), text);
	if (!envelope.present) {
		sqlite3_result_value(context, values[5]);
		return;
	}
	const auto table = reinterpret_cast<const char*>(
		sqlite3_value_text(values[0]));
	const auto field = reinterpret_cast<const char*>(
		sqlite3_value_text(values[4]));
	const auto rowContext = MessageContext(
		table ? table : "",
		sqlite3_value_int64(values[1]),
		sqlite3_value_int64(values[2]),
		sqlite3_value_int64(values[3]),
		field ? field : "");
	const auto state = static_cast<EnvelopeFunctions*>(
		sqlite3_user_data(context));
	auto plain = std::vector<unsigned char>();
	if (!state || !TryOpenEnvelope(envelope, rowContext, state->open, plain)) {
		sqlite3_result_error(
			context,
			"cannot authenticate legacy FGV message envelope",
			-1);
		return;
	}
	if (text) {
		const auto bytes = plain.empty()
			? ""
			: reinterpret_cast<const char*>(plain.data());
		sqlite3_result_text(context, bytes, int(plain.size()), SQLITE_TRANSIENT);
	} else if (plain.empty()) {
		sqlite3_result_zeroblob(context, 0);
	} else {
		sqlite3_result_blob(
			context,
			plain.data(),
			int(plain.size()),
			SQLITE_TRANSIENT);
	}
}

void OpenSqliteText(
		sqlite3_context *context,
		int count,
		sqlite3_value **values) {
	OpenSqliteValue(context, count, values, true);
}

void OpenSqliteBlob(
		sqlite3_context *context,
		int count,
		sqlite3_value **values) {
	OpenSqliteValue(context, count, values, false);
}

class EnvelopeFunctionsRegistration
{
public:
	EnvelopeFunctionsRegistration(
			sqlite3 *db,
			EnvelopeFunctions &functions)
	: _db(db) {
		_code = sqlite3_create_function_v2(
			_db,
			"fresh_open_text",
			6,
			SQLITE_UTF8,
			&functions,
			OpenSqliteText,
			nullptr,
			nullptr,
			nullptr);
		if (_code == SQLITE_OK) {
			_code = sqlite3_create_function_v2(
				_db,
				"fresh_open_blob",
				6,
				SQLITE_UTF8,
				&functions,
				OpenSqliteBlob,
				nullptr,
				nullptr,
				nullptr);
			_textRegistered = true;
		}
	}
	~EnvelopeFunctionsRegistration() {
		if (_code == SQLITE_OK) {
			sqlite3_create_function_v2(
				_db,
				"fresh_open_blob",
				6,
				SQLITE_UTF8,
				nullptr,
				nullptr,
				nullptr,
				nullptr,
				nullptr);
		}
		if (_textRegistered) {
			sqlite3_create_function_v2(
				_db,
				"fresh_open_text",
				6,
				SQLITE_UTF8,
				nullptr,
				nullptr,
				nullptr,
				nullptr,
				nullptr);
		}
	}
	[[nodiscard]] bool ok() const {
		return _code == SQLITE_OK;
	}

private:
	sqlite3 *_db = nullptr;
	int _code = SQLITE_OK;
	bool _textRegistered = false;
};

[[nodiscard]] bool CheckSecretEnvelopeColumn(
		sqlite3 *db,
		const std::string &schema,
		const std::string &table,
		const std::string &column,
		FreshMigrationV4::OpenEnvelope openEnvelope,
		std::string &error) {
	const auto c = Columns(db, schema, table, "r.");
	if (!c.ok()) {
		error = c.error();
		return false;
	}
	if (!c.has(column)) {
		return true;
	}
	const auto isChat = (table == "SecretChat");
	const auto query = Statement(
		db,
		"SELECT " + c.number("userId")
			+ ", " + c.number("chatId")
			+ (isChat ? "" : ", " + c.number("randomId"))
			+ ", r." + Quote(column)
			+ " FROM " + schema + "." + Quote(table) + " r");
	if (!query.ok()) {
		error = query.error();
		return false;
	}
	auto code = SQLITE_OK;
	while ((code = sqlite3_step(query.get())) == SQLITE_ROW) {
		const auto index = isChat ? 2 : 3;
		const auto type = sqlite3_column_type(query.get(), index);
		if (type != SQLITE_BLOB) {
			if (type == SQLITE_TEXT) {
				const auto size = sqlite3_column_bytes(query.get(), index);
				const auto data = sqlite3_column_text(query.get(), index);
				auto envelope = ReadEnvelope(data, size_t(size), true);
				if (!envelope.present) {
					envelope = ReadEnvelope(data, size_t(size), false);
				}
				if (envelope.present) {
					error = "Legacy FGV envelope has an unexpected storage type in "
						+ schema + "." + table + "." + column
						+ "; refusing migration before copying data";
					return false;
				}
			}
			continue;
		}
		const auto size = sqlite3_column_bytes(query.get(), index);
		const auto data = static_cast<const unsigned char*>(
			sqlite3_column_blob(query.get(), index));
		const auto envelope = ReadEnvelope(data, size_t(size), false);
		if (!envelope.present) {
			continue;
		}
		if (!envelope.supported) {
			error = "Unsupported legacy FGV format in "
				+ schema + "." + table + "." + column
				+ "; refusing migration before copying data";
			return false;
		}
		const auto userId = sqlite3_column_int64(query.get(), 0);
		const auto chatId = sqlite3_column_int64(query.get(), 1);
		const auto context = isChat
			? SecretChatContext(userId, chatId)
			: SecretMessageContext(
				userId,
				chatId,
				sqlite3_column_int64(query.get(), 2));
		auto plain = std::vector<unsigned char>();
		if (!TryOpenEnvelope(envelope, context, openEnvelope, plain)) {
			error = "Cannot authenticate legacy FGV envelope in "
				+ schema + "." + table + "." + column
				+ "; refusing migration before copying data";
			return false;
		}
	}
	if (code != SQLITE_DONE) {
		error = sqlite3_errmsg(db);
		return false;
	}
	return true;
}

[[nodiscard]] bool ValidateLegacyEnvelopes(
		sqlite3 *db,
		const std::string &schema,
		FreshMigrationV4::OpenEnvelope openEnvelope,
		std::string &error) {
	for (const auto &table : { std::string("DeletedMessage"), std::string("EditedMessage") }) {
		auto exists = false;
		if (!TableExists(db, schema, table, exists, error)) {
			return false;
		} else if (!exists) {
			continue;
		}
		if (!CheckMessageEnvelopes(db, schema, table, openEnvelope, error)) {
			return false;
		}
	}
	auto secretChatExists = false;
	if (!TableExists(db, schema, "SecretChat", secretChatExists, error)) {
		return false;
	}
	if (secretChatExists
		&& !CheckSecretEnvelopeColumn(
			db,
			schema,
			"SecretChat",
			"keyData",
			openEnvelope,
			error)) {
		return false;
	}
	auto secretMessageExists = false;
	if (!TableExists(db, schema, "SecretMessage", secretMessageExists, error)) {
		return false;
	}
	if (secretMessageExists
		&& !CheckSecretEnvelopeColumn(
			db,
			schema,
			"SecretMessage",
			"payload",
			openEnvelope,
			error)) {
		return false;
	}
	return true;
}

// The columns that stay in the compact row, in the order of the target.
[[nodiscard]] std::string CommonSelect(
		const Columns &c,
		const std::string &table) {
	return c.number("topicId")
		+ ", " + c.number("fromId")
		+ ", " + c.number("groupedId")
		+ ", " + c.number("date")
		+ ", " + c.number("flags")
		+ ", CASE WHEN " + c.number("editDate") + " = " + c.number("entityCreateDate")
			+ " THEN 0 ELSE " + c.number("editDate") + " END"
		+ ", " + c.number("views")
		+ ", " + c.number("replyMessageId")
		+ ", " + c.number("replyTopId")
		+ ", " + c.number("replyForumTopic")
		+ ", " + c.number("entityCreateDate")
		+ ", " + c.openText(table, "text")
		+ ", " + c.openBlob(table, "textEntities")
		+ ", " + c.openText(table, "mediaPath")
		+ ", " + c.number("documentType")
		+ ", " + c.openBlob(table, "documentSerialized")
		+ ", " + c.openText(table, "postAuthor")
		+ ", X''";
}

constexpr auto kCommonTarget =
	"topicId, fromId, groupedId, date, flags, editDate, views, "
	"replyMessageId, replyTopId, replyForumTopic, entityCreateDate, "
	"text, textEntities, mediaPath, documentType, documentSerialized, "
	"postAuthor, extra";

// The columns that the application leaves empty, the row needs extra if any is set.
[[nodiscard]] std::string RareSelect(
		const Columns &c,
		const std::string &table) {
	return (c.has("peerId") ? c.number("peerId") : "abs(" + c.number("dialogId") + ")")
		+ ", " + c.number("fwdFlags")
		+ ", " + c.number("fwdFromId")
		+ ", " + c.openText(table, "fwdName")
		+ ", " + c.number("fwdDate")
		+ ", " + c.openText(table, "fwdPostAuthor")
		+ ", " + c.number("replyFlags")
		+ ", " + c.number("replyPeerId")
		+ ", " + c.openBlob(table, "replySerialized")
		+ ", " + c.openBlob(table, "replyMarkupSerialized")
		+ ", " + c.openText(table, "hqThumbPath")
		+ ", " + c.openBlob(table, "thumbsSerialized")
		+ ", " + c.openBlob(table, "documentAttributesSerialized")
		+ ", " + c.openText(table, "mimeType");
}

[[nodiscard]] std::string RareCondition(const Columns &c) {
	auto condition = std::string("(");
	const auto add = [&](const std::string &part) {
		if (condition.size() > 1) {
			condition += " OR ";
		}
		condition += part;
	};
	if (c.has("peerId")) {
		add(c.number("peerId") + " != abs(" + c.number("dialogId") + ")");
	}
	for (const auto name : {"fwdFlags", "fwdFromId", "fwdDate", "replyFlags", "replyPeerId"}) {
		if (c.has(name)) {
			add(c.number(name) + " != 0");
		}
	}
	for (const auto name : {"fwdName", "fwdPostAuthor", "hqThumbPath", "mimeType"}) {
		if (c.has(name)) {
			add(c.text(name) + " != ''");
		}
	}
	for (const auto name : {
		"replySerialized",
		"replyMarkupSerialized",
		"thumbsSerialized",
		"documentAttributesSerialized",
	}) {
		if (c.has(name)) {
			add("length(" + c.blob(name) + ") > 0");
		}
	}
	return (condition.size() > 1) ? condition + ")" : "0";
}

[[nodiscard]] std::vector<char> Blob(sqlite3_stmt *statement, int column) {
	const auto data = static_cast<const char*>(sqlite3_column_blob(statement, column));
	const auto size = sqlite3_column_bytes(statement, column);
	return data ? std::vector<char>(data, data + size) : std::vector<char>();
}

[[nodiscard]] std::string Text(sqlite3_stmt *statement, int column) {
	const auto data = reinterpret_cast<const char*>(sqlite3_column_text(statement, column));
	const auto size = sqlite3_column_bytes(statement, column);
	return data ? std::string(data, size) : std::string();
}

// Reads the rare columns, which start at the given index of the statement.
[[nodiscard]] FreshMessageRows::Extra ReadExtra(sqlite3_stmt *statement, int from, long long dialogId) {
	auto extra = FreshMessageRows::Extra();
	const auto peerId = sqlite3_column_int64(statement, from + 0);
	const auto absolute = dialogId < 0 ? -dialogId : dialogId;
	if (peerId != absolute) {
		extra.peerId = peerId ? peerId : -1;
	}
	extra.fwdFlags = sqlite3_column_int(statement, from + 1);
	extra.fwdFromId = sqlite3_column_int64(statement, from + 2);
	extra.fwdName = Text(statement, from + 3);
	extra.fwdDate = sqlite3_column_int(statement, from + 4);
	extra.fwdPostAuthor = Text(statement, from + 5);
	extra.replyFlags = sqlite3_column_int(statement, from + 6);
	extra.replyPeerId = sqlite3_column_int64(statement, from + 7);
	extra.replySerialized = Blob(statement, from + 8);
	extra.replyMarkupSerialized = Blob(statement, from + 9);
	extra.hqThumbPath = Text(statement, from + 10);
	extra.thumbsSerialized = Blob(statement, from + 11);
	extra.documentAttributesSerialized = Blob(statement, from + 12);
	extra.mimeType = Text(statement, from + 13);
	return extra;
}

[[nodiscard]] bool WriteExtras(
		sqlite3 *db,
		const std::string &select,
		const std::string &update,
		bool withRevision,
		std::string &error) {
	const auto read = Statement(db, select);
	if (!read.ok()) {
		error = read.error();
		return false;
	}
	const auto write = Statement(db, update);
	if (!write.ok()) {
		error = write.error();
		return false;
	}
	auto code = SQLITE_OK;
	while ((code = sqlite3_step(read.get())) == SQLITE_ROW) {
		const auto userId = sqlite3_column_int64(read.get(), 0);
		const auto dialogId = sqlite3_column_int64(read.get(), 1);
		const auto messageId = sqlite3_column_int64(read.get(), 2);
		const auto revision = sqlite3_column_int64(read.get(), 3);
		const auto extra = FreshMessageRows::EncodeExtra(
			ReadExtra(read.get(), 4, dialogId));
		if (extra.empty()) {
			continue;
		}
		sqlite3_reset(write.get());
		sqlite3_bind_blob(write.get(), 1, extra.data(), int(extra.size()), SQLITE_TRANSIENT);
		sqlite3_bind_int64(write.get(), 2, userId);
		sqlite3_bind_int64(write.get(), 3, dialogId);
		sqlite3_bind_int64(write.get(), 4, messageId);
		if (withRevision) {
			sqlite3_bind_int64(write.get(), 5, revision - 1);
		}
		if (sqlite3_step(write.get()) != SQLITE_DONE) {
			error = sqlite3_errmsg(db);
			return false;
		}
	}
	if (code != SQLITE_DONE) {
		error = sqlite3_errmsg(db);
		return false;
	}
	return true;
}

// Writes the rare columns of the rows into extra, the rows come from the select.
[[nodiscard]] std::string Source(const std::string &schema, const std::string &table) {
	return schema + "." + Quote(table);
}

[[nodiscard]] bool MigrateDeleted(
		sqlite3 *db,
		const std::string &schema,
		long long &count,
		std::string &error) {
	const auto c = Columns(db, schema, "DeletedMessage", "d.");
	if (!c.ok()) {
		error = c.error();
		return false;
	}
	const auto source = Source(schema, "DeletedMessage");
	// The last copy of every message and its place in the order of the key.
	if (!Exec(
		db,
		"CREATE TEMP TABLE fresh_keep_deleted (userId INTEGER, dialogId INTEGER, messageId INTEGER, "
		"fid INTEGER, PRIMARY KEY (userId, dialogId, messageId)) WITHOUT ROWID",
		error)
		|| !Exec(
			db,
			"INSERT INTO fresh_keep_deleted SELECT " + c.number("userId") + ", " + c.number("dialogId")
				+ ", " + c.number("messageId") + ", max(d.fakeId) FROM " + source
				+ " d GROUP BY 1, 2, 3",
			error)) {
		return false;
	}
	if (!Exec(
		db,
		std::string("INSERT INTO main.DeletedMessageV2 (userId, dialogId, messageId, ")
			+ kCommonTarget + ") SELECT "
			+ c.number("userId") + ", " + c.number("dialogId") + ", " + c.number("messageId")
			+ ", " + CommonSelect(c, "DeletedMessage")
			+ " FROM temp.fresh_keep_deleted k JOIN " + source + " d ON d.fakeId = k.fid"
			+ " ORDER BY k.userId, k.dialogId, k.messageId",
		error)) {
		return false;
	}
	const auto condition = RareCondition(c);
	if (condition != "0") {
		const auto select = "SELECT d.userId, d.dialogId, d.messageId, 0, "
			+ RareSelect(c, "DeletedMessage")
			+ " FROM " + source + " d WHERE " + condition
			+ " AND d.fakeId IN (SELECT fid FROM temp.fresh_keep_deleted)";
		if (!WriteExtras(
			db,
			select,
			"UPDATE main.DeletedMessageV2 SET extra = ?1 WHERE userId = ?2 AND dialogId = ?3 AND messageId = ?4",
			false,
			error)) {
			return false;
		}
	}
	const auto expected = Scalar(db, "SELECT count(*) FROM temp.fresh_keep_deleted", error);
	if (expected < 0) {
		return false;
	}
	count = Scalar(db, "SELECT count(*) FROM main.DeletedMessageV2", error);
	if (count < 0) {
		return false;
	}
	if (!Exec(db, "DROP TABLE temp.fresh_keep_deleted", error)) {
		return false;
	}
	if (expected < 0 || count != expected) {
		error = "The deleted messages do not match: " + std::to_string(count)
			+ " of " + std::to_string(expected);
		return false;
	}
	return true;
}

[[nodiscard]] bool MigrateEdited(
		sqlite3 *db,
		const std::string &schema,
		long long &count,
		std::string &error) {
	const auto c = Columns(db, schema, "EditedMessage");
	const auto d = Columns(db, schema, "EditedMessage", "d.");
	if (!c.ok()) {
		error = c.error();
		return false;
	} else if (!d.ok()) {
		error = d.error();
		return false;
	}
	const auto source = Source(schema, "EditedMessage");
	// The revisions in the order of the message and of the old identifier.
	if (!Exec(
		db,
		"CREATE TEMP TABLE fresh_keep_edited (userId INTEGER, dialogId INTEGER, messageId INTEGER, "
		"fid INTEGER, PRIMARY KEY (userId, dialogId, messageId, fid)) WITHOUT ROWID",
		error)
		|| !Exec(
			db,
			"INSERT INTO fresh_keep_edited SELECT " + d.number("userId") + ", " + d.number("dialogId")
				+ ", " + d.number("messageId") + ", d.fakeId FROM " + source + " d",
			error)) {
		return false;
	}
	if (!Exec(
		db,
		std::string("INSERT INTO main.EditedMessageV2 (userId, dialogId, messageId, ")
			+ kCommonTarget + ") SELECT "
			+ d.number("userId") + ", " + d.number("dialogId") + ", " + d.number("messageId")
			+ ", " + CommonSelect(d, "EditedMessage")
			+ " FROM temp.fresh_keep_edited k JOIN " + source + " d ON d.fakeId = k.fid"
			+ " ORDER BY k.userId, k.dialogId, k.messageId, k.fid",
		error)) {
		return false;
	}
	const auto condition = RareCondition(c);
	if (condition != "0") {
		const auto revision = std::string(
			"row_number() OVER (PARTITION BY userId, dialogId, messageId ORDER BY fakeId)");
		const auto select = "SELECT userId, dialogId, messageId, revision, "
			"peerId, fwdFlags, fwdFromId, fwdName, fwdDate, fwdPostAuthor, replyFlags, "
			"replyPeerId, replySerialized, replyMarkupSerialized, hqThumbPath, "
			"thumbsSerialized, documentAttributesSerialized, mimeType FROM (SELECT "
			+ c.number("userId") + " AS userId, " + c.number("dialogId") + " AS dialogId, "
			+ c.number("messageId") + " AS messageId, " + revision + " AS revision, "
			+ (c.has("peerId") ? c.number("peerId") : "abs(" + c.number("dialogId") + ")") + " AS peerId, "
			+ c.number("fwdFlags") + " AS fwdFlags, " + c.number("fwdFromId") + " AS fwdFromId, "
			+ c.openText("EditedMessage", "fwdName") + " AS fwdName, "
			+ c.number("fwdDate") + " AS fwdDate, "
			+ c.openText("EditedMessage", "fwdPostAuthor") + " AS fwdPostAuthor, "
			+ c.number("replyFlags") + " AS replyFlags, "
			+ c.number("replyPeerId") + " AS replyPeerId, "
			+ c.openBlob("EditedMessage", "replySerialized") + " AS replySerialized, "
			+ c.openBlob("EditedMessage", "replyMarkupSerialized") + " AS replyMarkupSerialized, "
			+ c.openText("EditedMessage", "hqThumbPath") + " AS hqThumbPath, "
			+ c.openBlob("EditedMessage", "thumbsSerialized") + " AS thumbsSerialized, "
			+ c.openBlob("EditedMessage", "documentAttributesSerialized")
			+ " AS documentAttributesSerialized, "
			+ c.openText("EditedMessage", "mimeType")
			+ " AS mimeType, " + condition + " AS rare FROM " + source + ") WHERE rare = 1";
		if (!WriteExtras(
			db,
			select,
			"UPDATE main.EditedMessageV2 SET extra = ?1 WHERE fakeId = (SELECT fakeId FROM main.EditedMessageV2 "
			"WHERE userId = ?2 AND dialogId = ?3 AND messageId = ?4 ORDER BY fakeId LIMIT 1 OFFSET ?5)",
			true,
			error)) {
			return false;
		}
	}
	const auto expected = Scalar(db, "SELECT count(*) FROM temp.fresh_keep_edited", error);
	if (expected < 0) {
		return false;
	}
	count = Scalar(db, "SELECT count(*) FROM main.EditedMessageV2", error);
	if (count < 0) {
		return false;
	}
	if (!Exec(db, "DROP TABLE temp.fresh_keep_edited", error)) {
		return false;
	}
	if (expected < 0 || count != expected) {
		error = "The edited messages do not match: " + std::to_string(count)
			+ " of " + std::to_string(expected);
		return false;
	}
	return true;
}

} // namespace

bool Preflight(
		sqlite3 *db,
		const char *schemaName,
		OpenEnvelope openEnvelope,
		std::string &error) {
	error.clear();
	return ValidateLegacyEnvelopes(
		db,
		schemaName ? schemaName : "main",
		openEnvelope,
		error);
}

Result Run(
		sqlite3 *db,
		const char *schemaName,
		OpenEnvelope openEnvelope) {
	const auto started = Clock::now();
	const auto schema = std::string(schemaName ? schemaName : "main");
	auto result = Result();
	if (!Preflight(db, schema.c_str(), openEnvelope, result.error)) {
		return result;
	}
	auto hasDeleted = false;
	auto hasEdited = false;
	if (!TableExists(db, schema, "DeletedMessage", hasDeleted, result.error)
		|| !TableExists(db, schema, "EditedMessage", hasEdited, result.error)) {
		return result;
	}
	if (!hasDeleted && !hasEdited) {
		result.ok = true;
		return result;
	}
	auto functions = EnvelopeFunctions{ openEnvelope };
	const auto registered = EnvelopeFunctionsRegistration(db, functions);
	if (!registered.ok()) {
		result.error = "Could not register legacy FGV migration functions: "
			+ std::string(sqlite3_errmsg(db));
		return result;
	}
	if (hasDeleted && !MigrateDeleted(db, schema, result.deleted, result.error)) {
		return result;
	}
	if (hasEdited && !MigrateEdited(db, schema, result.edited, result.error)) {
		return result;
	}
	if (schema == "main") {
		if (hasDeleted && !Exec(db, "DROP TABLE main.DeletedMessage", result.error)) {
			return result;
		}
		if (hasEdited && !Exec(db, "DROP TABLE main.EditedMessage", result.error)) {
			return result;
		}
	}
	result.ok = true;
	result.migrated = true;
	result.milliseconds = std::chrono::duration<double, std::milli>(
		Clock::now() - started).count();
	return result;
}

} // namespace FreshMigrationV4
