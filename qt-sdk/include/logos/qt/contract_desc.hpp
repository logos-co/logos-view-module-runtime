// logos/qt/contract_desc.hpp — Pure C++20 `.lcnbd` (logos-binding-description v1) reader and
// live `logos::sdk::schema::Document` builder.
//
// Zero Qt dependency: shared by both `LogosSdkQt::qt` (runtime QMetaObject & QAbstractListModel
// synthesis + pre-flight schema::validate) and the `logos-qt-gen` CLI tool.
#ifndef LOGOS_QT_CONTRACT_DESC_HPP
#define LOGOS_QT_CONTRACT_DESC_HPP

#include <logos/sdk/cbor.hpp>
#include <logos/sdk/expected.hpp>
#include <logos/sdk/schema.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace logos::qt {

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
#endif

inline std::string to_camel_case(std::string_view snake) {
    std::string out;
    out.reserve(snake.size());
    bool upper_next = false;
    for (char c : snake) {
        if (c == '_') {
            upper_next = !out.empty();
        } else if (upper_next) {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
            upper_next = false;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

inline std::string to_pascal_case(std::string_view snake) {
    std::string camel = to_camel_case(snake);
    if (!camel.empty()) {
        camel[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(camel[0])));
    }
    return camel;
}

inline std::string to_snake_case(std::string_view camel) {
    std::string out;
    out.reserve(camel.size() + 4);
    for (std::size_t i = 0; i < camel.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(camel[i]);
        if (std::isupper(c)) {
            if (i > 0 && camel[i - 1] != '_') {
                out.push_back('_');
            }
            out.push_back(static_cast<char>(std::tolower(c)));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

struct MethodDesc {
    std::string bare;               // Wire method name (e.g. "send_message" or "delivery_demo.send_message")
    std::string name;               // Qualified name (e.g. "delivery_demo.send_message")
    std::string local_name;         // Unqualified snake_case name (e.g. "send_message")
    std::string camel_name;         // camelCase QML slot name (e.g. "sendMessage")
    std::string name_space;
    std::string request_decl;
    std::string response_decl;
    std::uint32_t doc_index = 0;
    bool sensitive_request = false;
    bool sensitive_response = false;
    ::logos::sdk::schema::At request_schema{};
    ::logos::sdk::schema::At response_schema{};
};

struct EventDesc {
    std::string id;                 // Full event identifier (e.g. "delivery_demo.message_received_event")
    std::string name_space;
    std::string local_name;         // Without namespace prefix (e.g. "message_received_event")
    std::string signal_snake;       // Without trailing "_event" (e.g. "message_received")
    std::string signal_camel;       // camelCase signal name (e.g. "messageReceived")
    std::uint32_t doc_index = 0;
    ::logos::sdk::schema::At payload_schema{};
};

struct ViewStateFieldDesc {
    std::string snake_name;
    std::string camel_name;
    bool optional = false;
    ::logos::sdk::schema::At schema{};
    std::vector<std::string> enum_literals;  // Non-empty when field is a string-literal Choice
};

struct ViewStateDesc {
    bool present = false;
    std::string getter_method_bare;
    std::string changed_event_id;
    std::vector<ViewStateFieldDesc> fields;
};

struct ModelFieldDesc {
    std::string snake_name;
    std::string camel_name;
    bool optional = false;
    ::logos::sdk::schema::At schema{};
};

struct ModelDesc {
    std::string name;               // e.g. "messages" or "items"
    std::string camel_name;         // e.g. "messages"
    std::string snapshot_method;    // bare wire name for <model>_snapshot
    std::string delta_event_id;     // full event id for <model>_delta_event
    ::logos::sdk::schema::At snapshot_request_schema{};
    ::logos::sdk::schema::At snapshot_response_schema{};
    ::logos::sdk::schema::At delta_event_schema{};
    ::logos::sdk::schema::At row_schema{};
    std::vector<ModelFieldDesc> row_fields;
};

struct EnumDesc {
    std::string name;               // PascalCase enum name (e.g. "NodeState")
    std::string qualified_name;
    std::vector<std::string> values;
};

// Owned storage for one `logos::sdk::schema::Document` plus its live view.
struct RuntimeSchemaDoc {
    std::string name_space;
    std::string role;
    std::string place;
    std::optional<std::string> module_name;
    std::array<std::uint8_t, 32> root{};

    std::deque<std::string> strings;  // Stable backing storage for string_view members
    std::vector<::logos::sdk::schema::Node> nodes;
    std::vector<::logos::sdk::schema::Field> fields;
    std::vector<std::uint32_t> indices;
    std::vector<::logos::sdk::schema::Plan> plans;
    std::vector<::logos::sdk::schema::Branch> branches;
    std::vector<::logos::sdk::schema::Decl> decls;
    std::vector<const ::logos::sdk::schema::Document*> imports;
    ::logos::sdk::schema::Document doc{};

    std::string_view intern(std::string_view sv) {
        strings.emplace_back(sv);
        return strings.back();
    }

    void bind_spans() noexcept {
        doc.name_space = name_space;
        doc.root = root;
        doc.nodes = nodes;
        doc.fields = fields;
        doc.indices = indices;
        doc.plans = plans;
        doc.branches = branches;
        doc.decls = decls;
        doc.imports = imports;
    }
};

class ContractDescription {
public:
    ContractDescription() = default;
    ContractDescription(const ContractDescription&) = delete;
    ContractDescription& operator=(const ContractDescription&) = delete;

    std::string module_name;
    std::string primary_namespace;
    std::array<std::uint8_t, 32> primary_root{};
    std::vector<std::unique_ptr<RuntimeSchemaDoc>> docs;
    std::vector<MethodDesc> methods;
    std::vector<EventDesc> events;
    ViewStateDesc view_state;
    std::vector<ModelDesc> models;
    std::vector<EnumDesc> enums;

    const MethodDesc* find_method(std::string_view name) const noexcept {
        for (const auto& m : methods) {
            if (m.bare == name || m.name == name || m.local_name == name || m.camel_name == name) {
                return &m;
            }
        }
        return nullptr;
    }

    const EventDesc* find_event(std::string_view name) const noexcept {
        for (const auto& e : events) {
            if (e.id == name || e.local_name == name || e.signal_snake == name || e.signal_camel == name) {
                return &e;
            }
        }
        return nullptr;
    }

    const ModelDesc* find_model(std::string_view name) const noexcept {
        const std::string snake = to_snake_case(name);
        for (const auto& m : models) {
            if (m.name == name || m.camel_name == name || m.name == snake) {
                return &m;
            }
        }
        return nullptr;
    }

    // Follows LocalRef / ImportedRef chains to the concrete schema node.
    static ::logos::sdk::schema::At deref(::logos::sdk::schema::At at) noexcept {
        if (!at.doc || at.node == ::logos::sdk::schema::kNone) return {};
        for (int hops = 0; hops < 64; ++hops) {
            if (at.node >= at.doc->nodes.size()) return {};
            const auto& n = at.doc->nodes[at.node];
            if (n.kind == ::logos::sdk::schema::NodeKind::LocalRef ||
                n.kind == ::logos::sdk::schema::NodeKind::ImportedRef) {
                at = ::logos::sdk::schema::resolve(*at.doc, n);
                if (!at.doc || at.node == ::logos::sdk::schema::kNone) return {};
            } else {
                return at;
            }
        }
        return {};
    }

    // Extracts string-literal choice values if `at` resolves to a Choice of all-tstr Literals.
    static std::vector<std::string> extract_string_enum(::logos::sdk::schema::At at) {
        at = deref(at);
        if (!at.doc || at.node == ::logos::sdk::schema::kNone) return {};
        const auto& n = at.doc->nodes[at.node];
        if (n.kind != ::logos::sdk::schema::NodeKind::Choice || n.count == 0) return {};
        std::vector<std::string> vals;
        vals.reserve(n.count);
        for (std::uint32_t i = 0; i < n.count; ++i) {
            const auto arm_at = deref({at.doc, at.doc->indices[n.first + i]});
            if (!arm_at.doc || arm_at.node == ::logos::sdk::schema::kNone) return {};
            const auto& an = arm_at.doc->nodes[arm_at.node];
            if (an.kind != ::logos::sdk::schema::NodeKind::Literal ||
                an.literal.kind != ::logos::sdk::cbor::Kind::Text) {
                return {};
            }
            vals.emplace_back(an.literal.text);
        }
        return vals;
    }

    // Parses a `.lcnbd` binary buffer (`logos-binding-description` format version 1).
    static ::logos::sdk::Expected<std::shared_ptr<ContractDescription>, std::string> parse_lcnbd(
        std::span<const std::uint8_t> bytes);
};

namespace detail {

inline std::string_view strip_namespace(std::string_view qualified) noexcept {
    const auto dot = qualified.rfind('.');
    if (dot == std::string_view::npos) return qualified;
    return qualified.substr(dot + 1);
}

inline ::logos::sdk::Expected<::logos::sdk::schema::Scalar, std::string> parse_scalar(std::string_view s) {
    using S = ::logos::sdk::schema::Scalar;
    if (s == "bool") return S::Bool;
    if (s == "uint8") return S::Uint8;
    if (s == "uint16") return S::Uint16;
    if (s == "uint32") return S::Uint32;
    if (s == "uint64") return S::Uint64;
    if (s == "int8") return S::Int8;
    if (s == "int16") return S::Int16;
    if (s == "int32") return S::Int32;
    if (s == "int64") return S::Int64;
    if (s == "tstr") return S::Tstr;
    if (s == "bstr") return S::Bstr;
    return ::logos::sdk::unexpected(std::string("unknown scalar: ") + std::string(s));
}

struct PendingRef {
    std::uint32_t node_idx = 0;
    bool imported = false;
    bool common = false;
    std::uint32_t doc_idx = 0;
    std::string target;
};

inline ::logos::sdk::Expected<::logos::sdk::schema::Lit, std::string> parse_node_literal(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc) {
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("literal: not a map"));
    const auto* sc = v.find("scalar");
    if (!sc || !sc->is(cbor::Kind::Text)) return unexpected(std::string("literal: missing scalar"));
    schema::Lit lit{};
    const auto s = sc->text_view();
    if (s == "bool") {
        const auto* b = v.find("value_bool");
        if (!b || !b->is(cbor::Kind::Bool)) return unexpected(std::string("literal: missing value_bool"));
        lit.kind = cbor::Kind::Bool;
        lit.arg = b->as_bool() ? 1 : 0;
    } else if (s == "uint64") {
        const auto* u = v.find("value_unsigned");
        if (!u || !u->is(cbor::Kind::Uint)) return unexpected(std::string("literal: missing value_unsigned"));
        lit.kind = cbor::Kind::Uint;
        lit.arg = u->arg();
    } else if (s == "int64") {
        const auto* i = v.find("value_signed");
        if (!i || (!i->is(cbor::Kind::Uint) && !i->is(cbor::Kind::Nint)))
            return unexpected(std::string("literal: missing value_signed"));
        lit.kind = i->kind();
        lit.arg = i->arg();
    } else if (s == "tstr") {
        const auto* t = v.find("value_text");
        if (!t || !t->is(cbor::Kind::Text)) return unexpected(std::string("literal: missing value_text"));
        lit.kind = cbor::Kind::Text;
        lit.text = doc.intern(t->text_view());
    } else {
        return unexpected(std::string("literal: unknown scalar ") + std::string(s));
    }
    return lit;
}

inline ::logos::sdk::Expected<::logos::sdk::schema::Lit, std::string> parse_plan_literal(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc) {
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("plan_literal: not a map"));
    const auto* kind = v.find("cbor");
    if (!kind || !kind->is(cbor::Kind::Text)) return unexpected(std::string("plan_literal: missing cbor"));
    schema::Lit lit{};
    const auto k = kind->text_view();
    if (k == "bool") {
        const auto* b = v.find("value_bool");
        if (!b || !b->is(cbor::Kind::Bool)) return unexpected(std::string("plan_literal: missing value_bool"));
        lit.kind = cbor::Kind::Bool;
        lit.arg = b->as_bool() ? 1 : 0;
    } else if (k == "uint") {
        const auto* u = v.find("value_unsigned");
        if (!u || !u->is(cbor::Kind::Uint)) return unexpected(std::string("plan_literal: missing value_unsigned"));
        lit.kind = cbor::Kind::Uint;
        lit.arg = u->arg();
    } else if (k == "nint") {
        const auto* n = v.find("value_negative");
        if (!n || !n->is(cbor::Kind::Uint)) return unexpected(std::string("plan_literal: missing value_negative"));
        lit.kind = cbor::Kind::Nint;
        lit.arg = n->arg();
    } else if (k == "tstr") {
        const auto* t = v.find("value_text");
        if (!t || !t->is(cbor::Kind::Text)) return unexpected(std::string("plan_literal: missing value_text"));
        lit.kind = cbor::Kind::Text;
        lit.text = doc.intern(t->text_view());
    } else {
        return unexpected(std::string("plan_literal: unknown cbor kind ") + std::string(k));
    }
    return lit;
}

inline ::logos::sdk::Expected<std::uint32_t, std::string> parse_plan(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc) {
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("plan: not a map"));
    const auto* kind = v.find("plan");
    if (!kind || !kind->is(cbor::Kind::Text)) return unexpected(std::string("plan: missing plan kind"));

    const auto at = static_cast<std::uint32_t>(doc.plans.size());
    doc.plans.emplace_back();

    if (kind->text_view() == "leaf") {
        const auto* arm = v.find("arm");
        if (!arm || !arm->is(cbor::Kind::Uint)) return unexpected(std::string("plan leaf: missing arm"));
        doc.plans[at].leaf = true;
        doc.plans[at].arm = static_cast<std::uint32_t>(arm->arg());
        return at;
    }

    if (kind->text_view() != "test") {
        return unexpected(std::string("plan: unknown kind ") + std::string(kind->text_view()));
    }

    const auto* test = v.find("test");
    const auto* branches_v = v.find("branches");
    if (!test || !test->is(cbor::Kind::Text) || !branches_v || !branches_v->is(cbor::Kind::Array)) {
        return unexpected(std::string("plan test: missing test or branches"));
    }

    schema::Plan p{};
    p.leaf = false;
    const auto t = test->text_view();
    if (t == "major type") p.test = schema::Test::MajorType;
    else if (t == "scalar literal") p.test = schema::Test::ScalarLiteral;
    else if (t == "tuple length") p.test = schema::Test::TupleLength;
    else if (t == "map-field literal") p.test = schema::Test::FieldLiteral;
    else return unexpected(std::string("plan test: unknown test ") + std::string(t));

    if (const auto* f = v.find("field"); f && f->is(cbor::Kind::Text)) {
        p.field = doc.intern(f->text_view());
    }

    std::vector<schema::Branch> local_branches;
    local_branches.reserve(branches_v->items().size());
    for (const auto& bv : branches_v->items()) {
        if (!bv.is(cbor::Kind::Map)) return unexpected(std::string("branch: not a map"));
        const auto* ov = bv.find("outcome");
        if (!ov || !ov->is(cbor::Kind::Map)) return unexpected(std::string("branch: missing outcome"));
        const auto* okind = ov->find("outcome");
        if (!okind || !okind->is(cbor::Kind::Text)) return unexpected(std::string("outcome: missing kind"));

        schema::Branch br{};
        const auto ok = okind->text_view();
        if (ok == "major") {
            const auto* m = ov->find("major");
            if (!m || !m->is(cbor::Kind::Uint)) return unexpected(std::string("outcome major: missing major"));
            br.outcome = schema::Outcome::Major;
            br.major = static_cast<std::uint8_t>(m->arg());
        } else if (ok == "literal") {
            const auto* lv = ov->find("literal");
            if (!lv) return unexpected(std::string("outcome literal: missing literal"));
            auto lit = parse_plan_literal(*lv, doc);
            if (!lit) return unexpected(lit.error());
            br.outcome = schema::Outcome::Literal;
            br.literal = *lit;
        } else if (ok == "length") {
            const auto* lv = ov->find("length");
            if (!lv || !lv->is(cbor::Kind::Uint)) return unexpected(std::string("outcome length: missing length"));
            br.outcome = schema::Outcome::Length;
            br.length = lv->arg();
        } else if (ok == "absent") {
            br.outcome = schema::Outcome::Absent;
        } else if (ok == "other") {
            br.outcome = schema::Outcome::Other;
        } else if (ok == "not-applicable") {
            br.outcome = schema::Outcome::NotApplicable;
        } else {
            return unexpected(std::string("outcome: unknown kind ") + std::string(ok));
        }

        if (const auto* nv = bv.find("next"); nv != nullptr) {
            auto next_idx = parse_plan(*nv, doc);
            if (!next_idx) return unexpected(next_idx.error());
            br.next = *next_idx;
        } else {
            br.next = schema::kNone;
        }
        local_branches.push_back(br);
    }

    p.first = static_cast<std::uint32_t>(doc.branches.size());
    p.count = static_cast<std::uint32_t>(local_branches.size());
    for (const auto& br : local_branches) doc.branches.push_back(br);
    doc.plans[at] = p;
    return at;
}

inline ::logos::sdk::Expected<std::uint32_t, std::string> parse_node(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc, std::vector<PendingRef>& refs) {
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("node: not a map"));
    const auto* kind_v = v.find("node");
    if (!kind_v || !kind_v->is(cbor::Kind::Text)) return unexpected(std::string("node: missing kind"));

    const auto at = static_cast<std::uint32_t>(doc.nodes.size());
    doc.nodes.emplace_back();
    schema::Node out{};
    const auto k = kind_v->text_view();

    if (k == "primitive") {
        out.kind = schema::NodeKind::Primitive;
        const auto* sc = v.find("scalar");
        if (!sc || !sc->is(cbor::Kind::Text)) return unexpected(std::string("primitive: missing scalar"));
        auto s = parse_scalar(sc->text_view());
        if (!s) return unexpected(s.error());
        out.scalar = *s;
        if (const auto* sz = v.find("size"); sz && sz->is(cbor::Kind::Map)) {
            const auto* mn = sz->find("min");
            const auto* mx = sz->find("max");
            if (mn && mn->is(cbor::Kind::Uint) && mx && mx->is(cbor::Kind::Uint)) {
                out.sized = true;
                out.min = mn->arg();
                out.max = mx->arg();
            }
        }
    } else if (k == "literal") {
        out.kind = schema::NodeKind::Literal;
        const auto* lv = v.find("literal");
        if (!lv) return unexpected(std::string("literal node: missing literal"));
        auto lit = parse_node_literal(*lv, doc);
        if (!lit) return unexpected(lit.error());
        out.literal = *lit;
    } else if (k == "map") {
        out.kind = schema::NodeKind::Map;
        const auto* fv = v.find("fields");
        const auto* ov = v.find("order");
        if (!fv || !fv->is(cbor::Kind::Array)) return unexpected(std::string("map node: missing fields"));
        std::vector<schema::Field> local_fields;
        local_fields.reserve(fv->items().size());
        for (const auto& f : fv->items()) {
            if (!f.is(cbor::Kind::Map)) return unexpected(std::string("map field: not a map"));
            const auto* fn = f.find("name");
            const auto* fo = f.find("optional");
            const auto* fnode = f.find("node");
            if (!fn || !fn->is(cbor::Kind::Text) || !fo || !fo->is(cbor::Kind::Bool) || !fnode) {
                return unexpected(std::string("map field: invalid shape"));
            }
            auto child_idx = parse_node(*fnode, doc, refs);
            if (!child_idx) return unexpected(child_idx.error());
            local_fields.push_back(schema::Field{doc.intern(fn->text_view()), fo->as_bool(), *child_idx});
        }
        out.first = static_cast<std::uint32_t>(doc.fields.size());
        out.count = static_cast<std::uint32_t>(local_fields.size());
        for (const auto& f : local_fields) doc.fields.push_back(f);

        out.order = static_cast<std::uint32_t>(doc.indices.size());
        if (ov && ov->is(cbor::Kind::Array) && ov->items().size() == local_fields.size()) {
            for (const auto& idx : ov->items()) {
                if (!idx.is(cbor::Kind::Uint)) return unexpected(std::string("map order: not uint"));
                doc.indices.push_back(static_cast<std::uint32_t>(idx.arg()));
            }
        } else {
            for (std::uint32_t i = 0; i < out.count; ++i) doc.indices.push_back(i);
        }
    } else if (k == "list") {
        out.kind = schema::NodeKind::List;
        const auto* ev = v.find("element");
        if (!ev) return unexpected(std::string("list node: missing element"));
        auto elem = parse_node(*ev, doc, refs);
        if (!elem) return unexpected(elem.error());
        out.child = *elem;
    } else if (k == "tuple") {
        out.kind = schema::NodeKind::Tuple;
        const auto* iv = v.find("items");
        if (!iv || !iv->is(cbor::Kind::Array)) return unexpected(std::string("tuple node: missing items"));
        std::vector<std::uint32_t> local_items;
        local_items.reserve(iv->items().size());
        for (const auto& item : iv->items()) {
            auto idx = parse_node(item, doc, refs);
            if (!idx) return unexpected(idx.error());
            local_items.push_back(*idx);
        }
        out.first = static_cast<std::uint32_t>(doc.indices.size());
        out.count = static_cast<std::uint32_t>(local_items.size());
        for (std::uint32_t idx : local_items) doc.indices.push_back(idx);
    } else if (k == "choice") {
        out.kind = schema::NodeKind::Choice;
        const auto* av = v.find("arms");
        const auto* pv = v.find("plan");
        if (!av || !av->is(cbor::Kind::Array) || !pv) return unexpected(std::string("choice node: missing arms/plan"));
        std::vector<std::uint32_t> local_arms;
        local_arms.reserve(av->items().size());
        for (const auto& arm : av->items()) {
            auto idx = parse_node(arm, doc, refs);
            if (!idx) return unexpected(idx.error());
            local_arms.push_back(*idx);
        }
        auto plan_idx = parse_plan(*pv, doc);
        if (!plan_idx) return unexpected(plan_idx.error());
        out.first = static_cast<std::uint32_t>(doc.indices.size());
        out.count = static_cast<std::uint32_t>(local_arms.size());
        for (std::uint32_t idx : local_arms) doc.indices.push_back(idx);
        out.child = *plan_idx;
    } else if (k == "local-reference") {
        out.kind = schema::NodeKind::LocalRef;
        const auto* tv = v.find("target");
        if (!tv || !tv->is(cbor::Kind::Text)) return unexpected(std::string("local-reference: missing target"));
        refs.push_back(PendingRef{at, false, false, 0, std::string(tv->text_view())});
    } else if (k == "imported-reference") {
        out.kind = schema::NodeKind::ImportedRef;
        const auto* dv = v.find("document");
        const auto* tv = v.find("target");
        if (!dv || !tv || !tv->is(cbor::Kind::Text)) {
            return unexpected(std::string("imported-reference: missing document/target"));
        }
        PendingRef r{at, true, false, 0, std::string(tv->text_view())};
        if (dv->is(cbor::Kind::Uint)) {
            r.doc_idx = static_cast<std::uint32_t>(dv->arg());
        } else if (dv->is(cbor::Kind::Text) && dv->text_view() == "common") {
            r.common = true;
        } else {
            return unexpected(std::string("imported-reference: invalid document field"));
        }
        refs.push_back(std::move(r));
    } else {
        return unexpected(std::string("node: unknown kind ") + std::string(k));
    }

    doc.nodes[at] = out;
    return at;
}

}  // namespace detail

inline ::logos::sdk::Expected<std::shared_ptr<ContractDescription>, std::string>
ContractDescription::parse_lcnbd(std::span<const std::uint8_t> bytes) {
    using namespace ::logos::sdk;
    auto root_res = cbor::decode(bytes);
    if (!root_res) {
        return unexpected(std::string("lcnbd decode failed: ") + root_res.error().what);
    }
    const cbor::Value& root = *root_res;
    if (!root.is(cbor::Kind::Map)) {
        return unexpected(std::string("lcnbd: root is not a CBOR map"));
    }
    const auto* fmt = root.find("format");
    if (!fmt || !fmt->is(cbor::Kind::Text) || fmt->text_view() != "logos-binding-description") {
        return unexpected(std::string("lcnbd: format is not \"logos-binding-description\""));
    }
    const auto* ver = root.find("version");
    if (!ver || !ver->is(cbor::Kind::Uint) || ver->arg() != 1) {
        return unexpected(std::string("lcnbd: unsupported format version (expected 1)"));
    }

    auto desc = std::make_shared<ContractDescription>();

    if (const auto* binding = root.find("binding"); binding && binding->is(cbor::Kind::Map)) {
        if (const auto* mod = binding->find("module"); mod && mod->is(cbor::Kind::Text)) {
            desc->module_name.assign(mod->text_view());
        }
    }

    const auto* docs_v = root.find("documents");
    if (!docs_v || !docs_v->is(cbor::Kind::Array)) {
        return unexpected(std::string("lcnbd: missing documents array"));
    }

    std::vector<std::vector<detail::PendingRef>> all_refs;
    all_refs.reserve(docs_v->items().size());

    for (const auto& dv : docs_v->items()) {
        if (!dv.is(cbor::Kind::Map)) return unexpected(std::string("lcnbd: document is not a map"));
        auto rdoc = std::make_unique<RuntimeSchemaDoc>();
        std::vector<detail::PendingRef> refs;

        if (const auto* ns = dv.find("namespace"); ns && ns->is(cbor::Kind::Text)) {
            rdoc->name_space.assign(ns->text_view());
        }
        if (const auto* role = dv.find("role"); role && role->is(cbor::Kind::Text)) {
            rdoc->role.assign(role->text_view());
        }
        if (const auto* place = dv.find("place"); place && place->is(cbor::Kind::Text)) {
            rdoc->place.assign(place->text_view());
        }
        if (const auto* mod = dv.find("module_name"); mod && mod->is(cbor::Kind::Text)) {
            rdoc->module_name = std::string(mod->text_view());
        }
        if (const auto* rt = dv.find("root"); rt && rt->is(cbor::Kind::Bytes) && rt->data().size() == 32) {
            std::copy(rt->data().begin(), rt->data().end(), rdoc->root.begin());
        }

        if (const auto* decls_v = dv.find("declarations"); decls_v && decls_v->is(cbor::Kind::Array)) {
            for (const auto& decl_v : decls_v->items()) {
                if (!decl_v.is(cbor::Kind::Map)) continue;
                const auto* kind_v = decl_v.find("kind");
                const auto* name_v = decl_v.find("name");
                if (!kind_v || !kind_v->is(cbor::Kind::Text) || !name_v || !name_v->is(cbor::Kind::Text)) {
                    continue;
                }
                if (kind_v->text_view() == "method") continue;
                const auto* body_v = decl_v.find("body");
                if (!body_v) return unexpected(std::string("lcnbd: body declaration missing body"));
                auto body_idx = detail::parse_node(*body_v, *rdoc, refs);
                if (!body_idx) return unexpected(body_idx.error());
                rdoc->decls.push_back(schema::Decl{rdoc->intern(name_v->text_view()), *body_idx});
            }
        }

        if (desc->primary_namespace.empty() && rdoc->place == "primary") {
            desc->primary_namespace = rdoc->name_space;
            desc->primary_root = rdoc->root;
            if (desc->module_name.empty() && rdoc->module_name) {
                desc->module_name = *rdoc->module_name;
            }
        }

        desc->docs.push_back(std::move(rdoc));
        all_refs.push_back(std::move(refs));
    }

    // Bind spans on all docs so `find_decl` works during ref resolution.
    for (auto& d : desc->docs) d->bind_spans();

    // Resolve LocalRef and ImportedRef targets across documents.
    for (std::size_t di = 0; di < desc->docs.size(); ++di) {
        auto& rdoc = *desc->docs[di];
        for (const auto& ref : all_refs[di]) {
            if (!ref.imported) {
                const std::uint32_t target_idx = schema::find_decl(rdoc.doc, ref.target);
                if (target_idx == schema::kNone) {
                    return unexpected("lcnbd: unresolved local-reference " + ref.target);
                }
                rdoc.nodes[ref.node_idx].child = target_idx;
            } else if (!ref.common) {
                if (ref.doc_idx >= desc->docs.size()) {
                    return unexpected("lcnbd: imported-reference document index out of range");
                }
                const auto& target_doc = *desc->docs[ref.doc_idx];
                const std::uint32_t target_idx = schema::find_decl(target_doc.doc, ref.target);
                if (target_idx == schema::kNone) {
                    return unexpected("lcnbd: unresolved imported-reference " + ref.target);
                }
                std::uint32_t slot = schema::kNone;
                for (std::uint32_t s = 0; s < rdoc.imports.size(); ++s) {
                    if (rdoc.imports[s] == &target_doc.doc) {
                        slot = s;
                        break;
                    }
                }
                if (slot == schema::kNone) {
                    slot = static_cast<std::uint32_t>(rdoc.imports.size());
                    rdoc.imports.push_back(&target_doc.doc);
                }
                rdoc.nodes[ref.node_idx].child = slot;
                rdoc.nodes[ref.node_idx].target = target_idx;
            } else {
                // Common schema ref (e.g. logos.error_code): keep unresolved slot safe if unused
                rdoc.nodes[ref.node_idx].kind = schema::NodeKind::Primitive;
                rdoc.nodes[ref.node_idx].scalar = schema::Scalar::Tstr;
            }
        }
        rdoc.bind_spans();
    }

    // Parse surface.methods and surface.events
    if (const auto* surf = root.find("surface"); surf && surf->is(cbor::Kind::Map)) {
        if (const auto* ms = surf->find("methods"); ms && ms->is(cbor::Kind::Array)) {
            for (const auto& mv : ms->items()) {
                if (!mv.is(cbor::Kind::Map)) continue;
                MethodDesc m;
                if (const auto* x = mv.find("bare"); x && x->is(cbor::Kind::Text)) m.bare.assign(x->text_view());
                if (const auto* x = mv.find("name"); x && x->is(cbor::Kind::Text)) m.name.assign(x->text_view());
                if (const auto* x = mv.find("namespace"); x && x->is(cbor::Kind::Text))
                    m.name_space.assign(x->text_view());
                if (const auto* x = mv.find("request"); x && x->is(cbor::Kind::Text))
                    m.request_decl.assign(x->text_view());
                if (const auto* x = mv.find("response"); x && x->is(cbor::Kind::Text))
                    m.response_decl.assign(x->text_view());
                if (const auto* x = mv.find("doc"); x && x->is(cbor::Kind::Uint))
                    m.doc_index = static_cast<std::uint32_t>(x->arg());
                if (const auto* x = mv.find("sensitive_request"); x && x->is(cbor::Kind::Bool))
                    m.sensitive_request = x->as_bool();
                if (const auto* x = mv.find("sensitive_response"); x && x->is(cbor::Kind::Bool))
                    m.sensitive_response = x->as_bool();

                m.local_name = std::string(detail::strip_namespace(m.name.empty() ? m.bare : m.name));
                m.camel_name = to_camel_case(m.local_name);
                if (m.doc_index < desc->docs.size()) {
                    const auto& d = desc->docs[m.doc_index]->doc;
                    m.request_schema = schema::declaration(d, m.request_decl);
                    m.response_schema = schema::declaration(d, m.response_decl);
                }
                desc->methods.push_back(std::move(m));
            }
        }
        if (const auto* es = surf->find("events"); es && es->is(cbor::Kind::Array)) {
            for (const auto& ev : es->items()) {
                if (!ev.is(cbor::Kind::Map)) continue;
                EventDesc e;
                if (const auto* x = ev.find("id"); x && x->is(cbor::Kind::Text)) e.id.assign(x->text_view());
                if (const auto* x = ev.find("namespace"); x && x->is(cbor::Kind::Text))
                    e.name_space.assign(x->text_view());
                if (const auto* x = ev.find("doc"); x && x->is(cbor::Kind::Uint))
                    e.doc_index = static_cast<std::uint32_t>(x->arg());

                e.local_name = std::string(detail::strip_namespace(e.id));
                std::string_view sig = e.local_name;
                constexpr std::string_view kSuffix = "_event";
                if (sig.size() > kSuffix.size() && sig.substr(sig.size() - kSuffix.size()) == kSuffix) {
                    sig = sig.substr(0, sig.size() - kSuffix.size());
                }
                e.signal_snake = std::string(sig);
                e.signal_camel = to_camel_case(sig);
                if (e.doc_index < desc->docs.size()) {
                    e.payload_schema = schema::declaration(desc->docs[e.doc_index]->doc, e.id);
                }
                desc->events.push_back(std::move(e));
            }
        }
    }

    // Discover view_state convention: get_view_state + view_state_changed_event
    const MethodDesc* get_vs = desc->find_method("get_view_state");
    if (get_vs != nullptr) {
        const auto resp_at = deref(get_vs->response_schema);
        if (resp_at.doc && resp_at.node != schema::kNone &&
            resp_at.doc->nodes[resp_at.node].kind == schema::NodeKind::Map) {
            desc->view_state.present = true;
            desc->view_state.getter_method_bare = get_vs->bare;
            if (const EventDesc* vs_ev = desc->find_event("view_state_changed_event")) {
                desc->view_state.changed_event_id = vs_ev->id;
            }
            const auto& map_node = resp_at.doc->nodes[resp_at.node];
            for (std::uint32_t i = 0; i < map_node.count; ++i) {
                const auto& f = resp_at.doc->fields[map_node.first + i];
                ViewStateFieldDesc vf;
                vf.snake_name = std::string(f.name);
                vf.camel_name = to_camel_case(f.name);
                vf.optional = f.optional;
                vf.schema = schema::At{resp_at.doc, f.node};
                vf.enum_literals = extract_string_enum(vf.schema);
                if (!vf.enum_literals.empty()) {
                    desc->enums.push_back(EnumDesc{to_pascal_case(f.name),
                                                   desc->primary_namespace + "." + vf.snake_name,
                                                   vf.enum_literals});
                }
                desc->view_state.fields.push_back(std::move(vf));
            }
        }
    }

    // Discover named string-literal enum type declarations
    for (const auto& rdoc : desc->docs) {
        for (const auto& d : rdoc->decls) {
            const auto vals = extract_string_enum({&rdoc->doc, d.body});
            if (!vals.empty()) {
                const std::string pascal = to_pascal_case(detail::strip_namespace(d.name));
                bool dup = false;
                for (const auto& existing : desc->enums) {
                    if (existing.name == pascal) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    desc->enums.push_back(EnumDesc{pascal, std::string(d.name), vals});
                }
            }
        }
    }

    // Discover list models: <model>_snapshot + <model>_delta_event
    constexpr std::string_view kSnapSuffix = "_snapshot";
    for (const auto& m : desc->methods) {
        if (m.local_name.size() <= kSnapSuffix.size()) continue;
        if (m.local_name.substr(m.local_name.size() - kSnapSuffix.size()) != kSnapSuffix) continue;
        const std::string model_name = m.local_name.substr(0, m.local_name.size() - kSnapSuffix.size());
        const EventDesc* delta_ev = desc->find_event(model_name + "_delta_event");
        if (!delta_ev) continue;

        ModelDesc md;
        md.name = model_name;
        md.camel_name = to_camel_case(model_name);
        md.snapshot_method = m.bare;
        md.delta_event_id = delta_ev->id;
        md.snapshot_request_schema = m.request_schema;
        md.snapshot_response_schema = m.response_schema;
        md.delta_event_schema = delta_ev->payload_schema;

        // Inspect `rows: [* Row]` inside snapshot_response to discover row fields/roles
        const auto resp_at = deref(m.response_schema);
        if (resp_at.doc && resp_at.node != schema::kNone &&
            resp_at.doc->nodes[resp_at.node].kind == schema::NodeKind::Map) {
            const auto& mn = resp_at.doc->nodes[resp_at.node];
            for (std::uint32_t i = 0; i < mn.count; ++i) {
                const auto& f = resp_at.doc->fields[mn.first + i];
                if (f.name == "rows") {
                    const auto list_at = deref({resp_at.doc, f.node});
                    if (list_at.doc && list_at.node != schema::kNone &&
                        list_at.doc->nodes[list_at.node].kind == schema::NodeKind::List) {
                        const auto row_at = deref({list_at.doc, list_at.doc->nodes[list_at.node].child});
                        md.row_schema = row_at;
                        if (row_at.doc && row_at.node != schema::kNone &&
                            row_at.doc->nodes[row_at.node].kind == schema::NodeKind::Map) {
                            const auto& rn = row_at.doc->nodes[row_at.node];
                            for (std::uint32_t j = 0; j < rn.count; ++j) {
                                const auto& rf = row_at.doc->fields[rn.first + j];
                                md.row_fields.push_back(ModelFieldDesc{
                                    std::string(rf.name),
                                    to_camel_case(rf.name),
                                    rf.optional,
                                    schema::At{row_at.doc, rf.node},
                                });
                            }
                        }
                    }
                    break;
                }
            }
        }
        desc->models.push_back(std::move(md));
    }

    return desc;
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

}  // namespace logos::qt

#endif  // LOGOS_QT_CONTRACT_DESC_HPP
