#include <logos/qt/cbor_variant.hpp>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <charconv>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace logos::qt {

namespace {

namespace cbor = ::logos::sdk::cbor;
namespace schema = ::logos::sdk::schema;

bool parse_hex_bytes(std::string_view hex, std::vector<std::uint8_t>& out) {
    if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        hex.remove_prefix(2);
    } else {
        return false;
    }
    if (hex.size() % 2 != 0) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

bool parse_uint64_string(std::string_view s, std::uint64_t& out) {
    if (s.empty()) return false;
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s.remove_prefix(2);
        base = 16;
    }
    if (s.empty()) return false;
    const char* first = s.data();
    const char* last = s.data() + s.size();
    auto [ptr, ec] = std::from_chars(first, last, out, base);
    return ec == std::errc{} && ptr == last;
}

bool parse_int64_string(std::string_view s, std::int64_t& out) {
    if (s.empty()) return false;
    bool neg = false;
    if (s[0] == '-') {
        neg = true;
        s.remove_prefix(1);
    }
    std::uint64_t mag = 0;
    if (!parse_uint64_string(s, mag)) return false;
    if (!neg) {
        if (mag > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return false;
        out = static_cast<std::int64_t>(mag);
        return true;
    }
    constexpr std::uint64_t kAbsMin =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1ULL;
    if (mag > kAbsMin) return false;
    if (mag == kAbsMin) {
        out = std::numeric_limits<std::int64_t>::min();
    } else {
        out = -static_cast<std::int64_t>(mag);
    }
    return true;
}

std::string nint_to_decimal(std::uint64_t arg) {
    // Represents -1 - arg.
    if (arg == std::numeric_limits<std::uint64_t>::max()) {
        return "-18446744073709551616";
    }
    return "-" + std::to_string(arg + 1ULL);
}

std::uint64_t unsigned_max(schema::Scalar s) noexcept {
    switch (s) {
        case schema::Scalar::Uint8: return std::numeric_limits<std::uint8_t>::max();
        case schema::Scalar::Uint16: return std::numeric_limits<std::uint16_t>::max();
        case schema::Scalar::Uint32: return std::numeric_limits<std::uint32_t>::max();
        case schema::Scalar::Uint64: return std::numeric_limits<std::uint64_t>::max();
        default: return 0;
    }
}

std::pair<std::int64_t, std::int64_t> signed_bounds(schema::Scalar s) noexcept {
    switch (s) {
        case schema::Scalar::Int8:
            return {std::numeric_limits<std::int8_t>::min(), std::numeric_limits<std::int8_t>::max()};
        case schema::Scalar::Int16:
            return {std::numeric_limits<std::int16_t>::min(), std::numeric_limits<std::int16_t>::max()};
        case schema::Scalar::Int32:
            return {std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()};
        case schema::Scalar::Int64:
            return {std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max()};
        default: return {0, 0};
    }
}

::logos::sdk::Expected<std::uint64_t, std::string> extract_uint64(const QVariant& v, std::string_view path) {
    switch (v.typeId()) {
        case QMetaType::Int: {
            const int n = v.toInt();
            if (n < 0) return ::logos::sdk::unexpected(std::string(path) + ": negative value for unsigned integer");
            return static_cast<std::uint64_t>(n);
        }
        case QMetaType::UInt: return static_cast<std::uint64_t>(v.toUInt());
        case QMetaType::LongLong: {
            const qlonglong n = v.toLongLong();
            if (n < 0) return ::logos::sdk::unexpected(std::string(path) + ": negative value for unsigned integer");
            return static_cast<std::uint64_t>(n);
        }
        case QMetaType::ULongLong: return static_cast<std::uint64_t>(v.toULongLong());
        case QMetaType::Double:
        case QMetaType::Float: {
            const double d = v.toDouble();
            if (!std::isfinite(d) || std::trunc(d) != d) {
                return ::logos::sdk::unexpected(std::string(path) + ": floating-point values are forbidden (IFC §1.7)");
            }
            if (d < 0.0 || d > static_cast<double>(kMaxSafeJsInteger)) {
                return ::logos::sdk::unexpected(
                    std::string(path) + ": JS number outside safe unsigned integer range (pass decimal string)");
            }
            return static_cast<std::uint64_t>(d);
        }
        case QMetaType::QString: {
            const QByteArray utf8 = v.toString().trimmed().toUtf8();
            std::uint64_t parsed = 0;
            if (!parse_uint64_string(std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
                                     parsed)) {
                return ::logos::sdk::unexpected(std::string(path) + ": invalid unsigned integer string");
            }
            return parsed;
        }
        default:
            return ::logos::sdk::unexpected(std::string(path) + ": expected unsigned integer");
    }
}

::logos::sdk::Expected<std::int64_t, std::string> extract_int64(const QVariant& v, std::string_view path) {
    switch (v.typeId()) {
        case QMetaType::Int: return static_cast<std::int64_t>(v.toInt());
        case QMetaType::UInt: return static_cast<std::int64_t>(v.toUInt());
        case QMetaType::LongLong: return static_cast<std::int64_t>(v.toLongLong());
        case QMetaType::ULongLong: {
            const qulonglong n = v.toULongLong();
            if (n > static_cast<qulonglong>(std::numeric_limits<std::int64_t>::max())) {
                return ::logos::sdk::unexpected(std::string(path) + ": unsigned value exceeds int64 max");
            }
            return static_cast<std::int64_t>(n);
        }
        case QMetaType::Double:
        case QMetaType::Float: {
            const double d = v.toDouble();
            if (!std::isfinite(d) || std::trunc(d) != d) {
                return ::logos::sdk::unexpected(std::string(path) + ": floating-point values are forbidden (IFC §1.7)");
            }
            if (d < -static_cast<double>(kMaxSafeJsInteger) || d > static_cast<double>(kMaxSafeJsInteger)) {
                return ::logos::sdk::unexpected(
                    std::string(path) + ": JS number outside safe signed integer range (pass decimal string)");
            }
            return static_cast<std::int64_t>(d);
        }
        case QMetaType::QString: {
            const QByteArray utf8 = v.toString().trimmed().toUtf8();
            std::int64_t parsed = 0;
            if (!parse_int64_string(std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
                                    parsed)) {
                return ::logos::sdk::unexpected(std::string(path) + ": invalid signed integer string");
            }
            return parsed;
        }
        default:
            return ::logos::sdk::unexpected(std::string(path) + ": expected signed integer");
    }
}

cbor::Value make_signed_cbor(std::int64_t n) {
    if (n >= 0) return cbor::Value::uint(static_cast<std::uint64_t>(n));
    // For negative n: CBOR Nint arg = -1 - n = static_cast<uint64_t>(-(n + 1))
    const auto mag = static_cast<std::uint64_t>(-(n + 1));
    return cbor::Value::nint(mag);
}

bool to_variant_map(const QVariant& v, QVariantMap& out) {
    if (v.typeId() == QMetaType::QVariantMap) {
        out = v.toMap();
        return true;
    }
    if (v.typeId() == QMetaType::QJsonObject) {
        out = v.toJsonObject().toVariantMap();
        return true;
    }
    return false;
}

bool to_variant_list(const QVariant& v, QVariantList& out) {
    if (v.typeId() == QMetaType::QVariantList) {
        out = v.toList();
        return true;
    }
    if (v.typeId() == QMetaType::QStringList) {
        const QStringList sl = v.toStringList();
        out.clear();
        out.reserve(sl.size());
        for (const QString& s : sl) out.append(s);
        return true;
    }
    if (v.typeId() == QMetaType::QJsonArray) {
        out = v.toJsonArray().toVariantList();
        return true;
    }
    return false;
}

}  // namespace

bool CborVariantCodec::isAbsent(const QVariant& val) {
    if (!val.isValid() || val.isNull()) return true;
    if (val.userType() == qMetaTypeId<QJSValue>()) {
        const QJSValue js = val.value<QJSValue>();
        return js.isUndefined() || js.isNull();
    }
    return false;
}

QVariant CborVariantCodec::unwrapJsValue(const QVariant& val) {
    if (val.userType() == qMetaTypeId<QJSValue>()) {
        const QJSValue js = val.value<QJSValue>();
        if (js.isUndefined() || js.isNull()) return QVariant();
        return js.toVariant();
    }
    return val;
}

std::string CborVariantCodec::formatSchemaPath(const std::vector<cbor::Value>& path) {
    std::string out = "$";
    for (const cbor::Value& seg : path) {
        if (seg.is(cbor::Kind::Text)) {
            out.push_back('.');
            out.append(seg.text_view());
        } else if (seg.is(cbor::Kind::Uint)) {
            out.push_back('[');
            out.append(std::to_string(seg.arg()));
            out.push_back(']');
        } else {
            out.append(".?");
        }
    }
    return out;
}

::logos::sdk::Expected<QVariant, std::string> CborVariantCodec::fromCbor(
    const cbor::Value& val, schema::At at, std::size_t depth) {
    if (depth > kMaxCodecDepth) {
        return ::logos::sdk::unexpected(std::string("CBOR nesting exceeds max depth"));
    }

    // Resolve schema references (and follow Choice selection if schema provided)
    schema::At resolved = ContractDescription::deref(at);
    while (resolved.doc && resolved.node != schema::kNone &&
           resolved.doc->nodes[resolved.node].kind == schema::NodeKind::Choice) {
        const auto& cn = resolved.doc->nodes[resolved.node];
        const std::uint32_t arm = schema::select(*resolved.doc, cn.child, val);
        if (arm == schema::kNone || arm >= cn.count) {
            resolved = {};
            break;
        }
        resolved = ContractDescription::deref({resolved.doc, resolved.doc->indices[cn.first + arm]});
    }

    switch (val.kind()) {
        case cbor::Kind::Bool:
            return QVariant(val.as_bool());
        case cbor::Kind::Uint: {
            const std::uint64_t u = val.arg();
            if (u <= kMaxSafeJsInteger) {
                return QVariant(static_cast<qlonglong>(u));
            }
            // Precision guard (§1A.5): > 2^53 - 1 exposed as decimal QString
            return QVariant(QString::number(static_cast<qulonglong>(u)));
        }
        case cbor::Kind::Nint: {
            const std::uint64_t a = val.arg();
            if (a < kMaxSafeJsInteger) {
                return QVariant(static_cast<qlonglong>(-1LL - static_cast<qlonglong>(a)));
            }
            return QVariant(QString::fromStdString(nint_to_decimal(a)));
        }
        case cbor::Kind::Text: {
            const auto sv = val.text_view();
            return QVariant(QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size())));
        }
        case cbor::Kind::Bytes: {
            const auto sp = val.data();
            return QVariant(QByteArray(reinterpret_cast<const char*>(sp.data()),
                                       static_cast<qsizetype>(sp.size())));
        }
        case cbor::Kind::Array: {
            QVariantList list;
            list.reserve(static_cast<qsizetype>(val.items().size()));
            const schema::Node* sn =
                (resolved.doc && resolved.node != schema::kNone) ? &resolved.doc->nodes[resolved.node] : nullptr;
            for (std::size_t i = 0; i < val.items().size(); ++i) {
                schema::At child_schema{};
                if (sn && sn->kind == schema::NodeKind::List) {
                    child_schema = {resolved.doc, sn->child};
                } else if (sn && sn->kind == schema::NodeKind::Tuple && i < sn->count) {
                    child_schema = {resolved.doc, resolved.doc->indices[sn->first + static_cast<std::uint32_t>(i)]};
                }
                auto item = fromCbor(val.items()[i], child_schema, depth + 1);
                if (!item) return ::logos::sdk::unexpected(item.error());
                list.append(std::move(*item));
            }
            return QVariant(std::move(list));
        }
        case cbor::Kind::Map: {
            QVariantMap map;
            const schema::Node* sn =
                (resolved.doc && resolved.node != schema::kNone) ? &resolved.doc->nodes[resolved.node] : nullptr;
            for (const cbor::Entry& e : val.entries()) {
                if (!e.key.is(cbor::Kind::Text)) {
                    return ::logos::sdk::unexpected(std::string("non-text map key cannot convert to QVariantMap"));
                }
                const auto ksv = e.key.text_view();
                schema::At field_schema{};
                if (sn && sn->kind == schema::NodeKind::Map) {
                    for (std::uint32_t i = 0; i < sn->count; ++i) {
                        const auto& f = resolved.doc->fields[sn->first + i];
                        if (f.name == ksv) {
                            field_schema = {resolved.doc, f.node};
                            break;
                        }
                    }
                }
                auto fv = fromCbor(e.value, field_schema, depth + 1);
                if (!fv) return ::logos::sdk::unexpected(fv.error());
                map.insert(QString::fromUtf8(ksv.data(), static_cast<qsizetype>(ksv.size())), std::move(*fv));
            }
            return QVariant(std::move(map));
        }
    }
    return ::logos::sdk::unexpected(std::string("unknown CBOR value kind"));
}

::logos::sdk::Expected<QVariant, std::string> CborVariantCodec::decodeToVariant(
    std::span<const std::uint8_t> cbor_bytes, schema::At schema_at) {
    auto dec = cbor::decode(cbor_bytes);
    if (!dec) {
        return ::logos::sdk::unexpected(std::string("CBOR decode error: ") + dec.error().what);
    }
    return fromCbor(*dec, schema_at, 0);
}

::logos::sdk::Expected<cbor::Value, std::string> CborVariantCodec::toCbor(
    const QVariant& raw_val, schema::At at, std::string_view path, std::size_t depth) {
    if (depth > kMaxCodecDepth) {
        return ::logos::sdk::unexpected(std::string(path) + ": nesting exceeds max depth");
    }

    const QVariant v = unwrapJsValue(raw_val);
    if (isAbsent(v)) {
        return ::logos::sdk::unexpected(std::string(path) + ": null/undefined is not a valid CBOR value (IFC §1.7)");
    }

    const schema::At resolved = ContractDescription::deref(at);
    if (!resolved.doc || resolved.node == schema::kNone) {
        // Untyped deterministic conversion
        switch (v.typeId()) {
            case QMetaType::Bool:
                return cbor::Value::boolean(v.toBool());
            case QMetaType::Int:
            case QMetaType::LongLong:
                return make_signed_cbor(static_cast<std::int64_t>(v.toLongLong()));
            case QMetaType::UInt:
            case QMetaType::ULongLong:
                return cbor::Value::uint(static_cast<std::uint64_t>(v.toULongLong()));
            case QMetaType::Float:
            case QMetaType::Double: {
                const double d = v.toDouble();
                if (!std::isfinite(d) || std::trunc(d) != d) {
                    return ::logos::sdk::unexpected(
                        std::string(path) + ": floating-point values are forbidden in Logos CBOR (IFC §1.7)");
                }
                if (d < -static_cast<double>(kMaxSafeJsInteger) || d > static_cast<double>(kMaxSafeJsInteger)) {
                    return ::logos::sdk::unexpected(std::string(path) + ": double outside exact 53-bit integer range");
                }
                return make_signed_cbor(static_cast<std::int64_t>(d));
            }
            case QMetaType::QString: {
                const QByteArray utf8 = v.toString().toUtf8();
                const std::string_view sv(utf8.constData(), static_cast<std::size_t>(utf8.size()));
                if (sv.find('\0') != std::string_view::npos) {
                    return ::logos::sdk::unexpected(std::string(path) + ": U+0000 forbidden in tstr (IFC §4.2)");
                }
                return cbor::Value::text(sv);
            }
            case QMetaType::QByteArray: {
                const QByteArray ba = v.toByteArray();
                return cbor::Value::bytes(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(ba.constData()), static_cast<std::size_t>(ba.size())));
            }
            default: break;
        }
        QVariantList list;
        if (to_variant_list(v, list)) {
            std::vector<cbor::Value> items;
            items.reserve(static_cast<std::size_t>(list.size()));
            for (qsizetype i = 0; i < list.size(); ++i) {
                auto elem = toCbor(list[i], {}, std::string(path) + "[" + std::to_string(i) + "]", depth + 1);
                if (!elem) return ::logos::sdk::unexpected(elem.error());
                items.push_back(std::move(*elem));
            }
            return cbor::Value::array(std::move(items));
        }
        QVariantMap map;
        if (to_variant_map(v, map)) {
            std::vector<cbor::Entry> entries;
            entries.reserve(static_cast<std::size_t>(map.size()));
            for (auto it = map.cbegin(); it != map.cend(); ++it) {
                if (isAbsent(it.value())) continue;
                const QByteArray kutf8 = it.key().toUtf8();
                const std::string_view ksv(kutf8.constData(), static_cast<std::size_t>(kutf8.size()));
                auto fv = toCbor(it.value(), {}, std::string(path) + "." + std::string(ksv), depth + 1);
                if (!fv) return ::logos::sdk::unexpected(fv.error());
                entries.push_back({cbor::Value::text(ksv), std::move(*fv)});
            }
            return cbor::Value::map(std::move(entries));
        }
        return ::logos::sdk::unexpected(std::string(path) + ": unsupported QVariant type " +
                                        std::string(v.typeName() ? v.typeName() : "unknown"));
    }

    const schema::Node& node = resolved.doc->nodes[resolved.node];
    switch (node.kind) {
        case schema::NodeKind::Primitive: {
            switch (node.scalar) {
                case schema::Scalar::Bool:
                    if (v.typeId() != QMetaType::Bool) {
                        return ::logos::sdk::unexpected(std::string(path) + ": expected bool");
                    }
                    return cbor::Value::boolean(v.toBool());

                case schema::Scalar::Uint8:
                case schema::Scalar::Uint16:
                case schema::Scalar::Uint32:
                case schema::Scalar::Uint64: {
                    auto u = extract_uint64(v, path);
                    if (!u) return ::logos::sdk::unexpected(u.error());
                    if (*u > unsigned_max(node.scalar)) {
                        return ::logos::sdk::unexpected(std::string(path) + ": unsigned integer out of range");
                    }
                    return cbor::Value::uint(*u);
                }

                case schema::Scalar::Int8:
                case schema::Scalar::Int16:
                case schema::Scalar::Int32:
                case schema::Scalar::Int64: {
                    auto n = extract_int64(v, path);
                    if (!n) return ::logos::sdk::unexpected(n.error());
                    const auto [lo, hi] = signed_bounds(node.scalar);
                    if (*n < lo || *n > hi) {
                        return ::logos::sdk::unexpected(std::string(path) + ": signed integer out of range");
                    }
                    return make_signed_cbor(*n);
                }

                case schema::Scalar::Tstr: {
                    if (v.typeId() != QMetaType::QString) {
                        return ::logos::sdk::unexpected(std::string(path) + ": expected string (tstr)");
                    }
                    const QByteArray utf8 = v.toString().toUtf8();
                    const std::string_view sv(utf8.constData(), static_cast<std::size_t>(utf8.size()));
                    if (sv.find('\0') != std::string_view::npos) {
                        return ::logos::sdk::unexpected(std::string(path) + ": U+0000 forbidden in tstr");
                    }
                    if (node.sized && (sv.size() < node.min || sv.size() > node.max)) {
                        return ::logos::sdk::unexpected(std::string(path) + ": string length out of bounds");
                    }
                    return cbor::Value::text(sv);
                }

                case schema::Scalar::Bstr: {
                    std::vector<std::uint8_t> bytes;
                    if (v.typeId() == QMetaType::QByteArray) {
                        const QByteArray ba = v.toByteArray();
                        bytes.assign(reinterpret_cast<const std::uint8_t*>(ba.constData()),
                                     reinterpret_cast<const std::uint8_t*>(ba.constData()) + ba.size());
                    } else if (v.typeId() == QMetaType::QString) {
                        const QByteArray utf8 = v.toString().trimmed().toUtf8();
                        const std::string_view sv(utf8.constData(), static_cast<std::size_t>(utf8.size()));
                        if (!parse_hex_bytes(sv, bytes)) {
                            return ::logos::sdk::unexpected(
                                std::string(path) + ": expected QByteArray or \"0x...\" hex string for bstr");
                        }
                    } else {
                        QVariantList list;
                        if (!to_variant_list(v, list)) {
                            return ::logos::sdk::unexpected(
                                std::string(path) + ": expected QByteArray or \"0x...\" hex string for bstr");
                        }
                        bytes.reserve(static_cast<std::size_t>(list.size()));
                        for (qsizetype i = 0; i < list.size(); ++i) {
                            auto b = extract_uint64(list[i], path);
                            if (!b || *b > 255) {
                                return ::logos::sdk::unexpected(std::string(path) + ": byte array element out of 0..255");
                            }
                            bytes.push_back(static_cast<std::uint8_t>(*b));
                        }
                    }
                    if (node.sized && (bytes.size() < node.min || bytes.size() > node.max)) {
                        return ::logos::sdk::unexpected(std::string(path) + ": byte string length out of bounds");
                    }
                    return cbor::Value::bytes(std::move(bytes));
                }
            }
            break;
        }

        case schema::NodeKind::Literal: {
            const auto& lit = node.literal;
            switch (lit.kind) {
                case cbor::Kind::Bool:
                    if (v.typeId() != QMetaType::Bool || v.toBool() != (lit.arg != 0)) {
                        return ::logos::sdk::unexpected(std::string(path) + ": boolean literal mismatch");
                    }
                    return cbor::Value::boolean(lit.arg != 0);
                case cbor::Kind::Uint: {
                    auto u = extract_uint64(v, path);
                    if (!u || *u != lit.arg) {
                        return ::logos::sdk::unexpected(std::string(path) + ": unsigned literal mismatch");
                    }
                    return cbor::Value::uint(lit.arg);
                }
                case cbor::Kind::Nint: {
                    auto n = extract_int64(v, path);
                    const cbor::Value expected_v = cbor::Value::nint(lit.arg);
                    if (!n || !(make_signed_cbor(*n) == expected_v)) {
                        return ::logos::sdk::unexpected(std::string(path) + ": signed literal mismatch");
                    }
                    return expected_v;
                }
                case cbor::Kind::Text: {
                    if (v.typeId() != QMetaType::QString) {
                        return ::logos::sdk::unexpected(std::string(path) + ": expected text literal \"" +
                                                        std::string(lit.text) + "\"");
                    }
                    const QByteArray utf8 = v.toString().toUtf8();
                    if (std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())) != lit.text) {
                        return ::logos::sdk::unexpected(std::string(path) + ": expected text literal \"" +
                                                        std::string(lit.text) + "\"");
                    }
                    return cbor::Value::text(lit.text);
                }
                default: break;
            }
            return ::logos::sdk::unexpected(std::string(path) + ": unsupported literal kind");
        }

        case schema::NodeKind::Map: {
            QVariantMap map;
            if (!to_variant_map(v, map)) {
                return ::logos::sdk::unexpected(std::string(path) + ": expected object/map");
            }

            std::unordered_set<std::string> consumed_keys;
            std::vector<cbor::Entry> entries;
            entries.reserve(node.count);

            for (std::uint32_t i = 0; i < node.count; ++i) {
                const schema::Field& f = resolved.doc->fields[node.first + i];
                const QString snake_key = QString::fromUtf8(f.name.data(), static_cast<qsizetype>(f.name.size()));
                const std::string camel = to_camel_case(f.name);
                const QString camel_key = QString::fromStdString(camel);

                auto it = map.constFind(snake_key);
                if (it != map.cend()) {
                    consumed_keys.insert(std::string(f.name));
                } else if (camel_key != snake_key) {
                    it = map.constFind(camel_key);
                    if (it != map.cend()) {
                        consumed_keys.insert(camel);
                    }
                }

                if (it == map.cend() || isAbsent(it.value())) {
                    if (f.optional) continue;
                    return ::logos::sdk::unexpected(std::string(path) + "." + std::string(f.name) +
                                                    ": missing required field");
                }

                auto fv = toCbor(it.value(), schema::At{resolved.doc, f.node},
                                 std::string(path) + "." + std::string(f.name), depth + 1);
                if (!fv) return ::logos::sdk::unexpected(fv.error());
                entries.push_back({cbor::Value::text(f.name), std::move(*fv)});
            }

            // Reject any unknown keys explicitly (maps are closed in Logos Core, COMMITMENT §9.1)
            for (auto it = map.cbegin(); it != map.cend(); ++it) {
                if (isAbsent(it.value())) continue;
                const std::string k = it.key().toUtf8().toStdString();
                if (consumed_keys.find(k) == consumed_keys.end()) {
                    return ::logos::sdk::unexpected(std::string(path) + "." + k + ": unknown map field");
                }
            }

            return cbor::Value::map(std::move(entries));
        }

        case schema::NodeKind::List: {
            QVariantList list;
            if (!to_variant_list(v, list)) {
                return ::logos::sdk::unexpected(std::string(path) + ": expected array");
            }
            std::vector<cbor::Value> items;
            items.reserve(static_cast<std::size_t>(list.size()));
            for (qsizetype i = 0; i < list.size(); ++i) {
                auto elem = toCbor(list[i], schema::At{resolved.doc, node.child},
                                   std::string(path) + "[" + std::to_string(i) + "]", depth + 1);
                if (!elem) return ::logos::sdk::unexpected(elem.error());
                items.push_back(std::move(*elem));
            }
            return cbor::Value::array(std::move(items));
        }

        case schema::NodeKind::Tuple: {
            QVariantList list;
            if (!to_variant_list(v, list)) {
                return ::logos::sdk::unexpected(std::string(path) + ": expected tuple array");
            }
            if (static_cast<std::uint32_t>(list.size()) != node.count) {
                return ::logos::sdk::unexpected(std::string(path) + ": tuple length mismatch");
            }
            std::vector<cbor::Value> items;
            items.reserve(node.count);
            for (std::uint32_t i = 0; i < node.count; ++i) {
                const std::uint32_t child = resolved.doc->indices[node.first + i];
                auto elem = toCbor(list[static_cast<qsizetype>(i)], schema::At{resolved.doc, child},
                                   std::string(path) + "[" + std::to_string(i) + "]", depth + 1);
                if (!elem) return ::logos::sdk::unexpected(elem.error());
                items.push_back(std::move(*elem));
            }
            return cbor::Value::array(std::move(items));
        }

        case schema::NodeKind::Choice: {
            std::string last_err;
            for (std::uint32_t i = 0; i < node.count; ++i) {
                const std::uint32_t arm_node = resolved.doc->indices[node.first + i];
                auto attempt = toCbor(v, schema::At{resolved.doc, arm_node}, path, depth + 1);
                if (attempt) {
                    std::vector<cbor::Value> vpath;
                    if (schema::validate(resolved, *attempt, vpath, false)) {
                        return attempt;
                    }
                    last_err = formatSchemaPath(vpath) + ": choice arm validation failed";
                } else {
                    last_err = attempt.error();
                }
            }
            return ::logos::sdk::unexpected(
                std::string(path) + ": value matched no choice arm" +
                (last_err.empty() ? "" : " (" + last_err + ")"));
        }

        default:
            return ::logos::sdk::unexpected(std::string(path) + ": unresolved schema reference");
    }

    return ::logos::sdk::unexpected(std::string(path) + ": conversion failed");
}

::logos::sdk::Expected<std::vector<std::uint8_t>, std::string> CborVariantCodec::encodeFromVariant(
    const QVariant& val, schema::At schema_at, bool marked) {
    auto cv = toCbor(val, schema_at, "$", 0);
    if (!cv) return ::logos::sdk::unexpected(cv.error());

    if (schema_at.doc && schema_at.node != schema::kNone) {
        std::vector<cbor::Value> vpath;
        if (!schema::validate(schema_at, *cv, vpath, marked)) {
            return ::logos::sdk::unexpected(formatSchemaPath(vpath) + ": schema validation failed");
        }
    }

    return cbor::encode(*cv);
}

}  // namespace logos::qt
