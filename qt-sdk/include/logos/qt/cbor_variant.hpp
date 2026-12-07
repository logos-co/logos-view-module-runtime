// logos/qt/cbor_variant.hpp — Deterministic schema-guided CBOR <-> QVariant / QJSValue codec.
//
// Enforces Basecamp Migration Plan §1A.5 & IFC §1.7:
//   - uint64 / int64 values exceeding IEEE-754 MAX_SAFE_INTEGER (2^53 - 1) decode as decimal
//     QStrings so QML/V4 never loses precision; decimal and "0x..." hex strings are accepted
//     back on encode for uint64 / int64 fields.
//   - bstr accepts QByteArray, ArrayBuffer, or "0x..." hex strings on input.
//   - undefined / null / invalid QVariant maps to an absent optional field (CBOR null is forbidden).
//   - Non-integer or non-finite JS doubles/floats are rejected (IFC §1.7).
#ifndef LOGOS_QT_CBOR_VARIANT_HPP
#define LOGOS_QT_CBOR_VARIANT_HPP

#include <logos/qt/contract_desc.hpp>
#include <logos/sdk/cbor.hpp>
#include <logos/sdk/expected.hpp>
#include <logos/sdk/schema.hpp>

#include <QJSValue>
#include <QString>
#include <QVariant>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace logos::qt {

inline constexpr std::uint64_t kMaxSafeJsInteger = 9007199254740991ULL;  // 2^53 - 1
inline constexpr std::size_t kMaxCodecDepth = 128;

struct CborVariantCodec {
    // Converts a decoded `logos::sdk::cbor::Value` into a QML-safe `QVariant`.
    static ::logos::sdk::Expected<QVariant, std::string> fromCbor(
        const ::logos::sdk::cbor::Value& val,
        ::logos::sdk::schema::At schema = {},
        std::size_t depth = 0);

    // Decodes deterministic CBOR bytes and converts into a QML-safe `QVariant`.
    static ::logos::sdk::Expected<QVariant, std::string> decodeToVariant(
        std::span<const std::uint8_t> cbor_bytes,
        ::logos::sdk::schema::At schema = {});

    // Converts a `QVariant` (which may wrap a `QJSValue`) into a deterministic `cbor::Value`,
    // guided by `schema` when provided.
    static ::logos::sdk::Expected<::logos::sdk::cbor::Value, std::string> toCbor(
        const QVariant& val,
        ::logos::sdk::schema::At schema = {},
        std::string_view path = "$",
        std::size_t depth = 0);

    // Converts `QVariant` to `cbor::Value`, validates against `schema` (if non-empty),
    // and encodes canonical CBOR bytes.
    static ::logos::sdk::Expected<std::vector<std::uint8_t>, std::string> encodeFromVariant(
        const QVariant& val,
        ::logos::sdk::schema::At schema = {},
        bool marked = false);

    // Formats a `logos::sdk::schema::validate` error path as a human-readable dotted path.
    static std::string formatSchemaPath(const std::vector<::logos::sdk::cbor::Value>& path);

    // Returns true if `val` represents JS undefined / null / invalid QVariant.
    static bool isAbsent(const QVariant& val);

    // Flattens a QJSValue (if wrapped in QVariant) to a plain QVariant container/scalar.
    static QVariant unwrapJsValue(const QVariant& val);
};

}  // namespace logos::qt

#endif  // LOGOS_QT_CBOR_VARIANT_HPP
