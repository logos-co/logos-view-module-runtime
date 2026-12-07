// tests/tst_qml_bridge_v2.cpp — Phase 1 Exit-Criteria Test Suite (headless QT_QPA_PLATFORM=offscreen).
//
// Wires a real QmlSandbox `Main.qml` through `LogosQmlBridge` v2 + `InProcessAppRouteSession`
// to a real C++20 `logos-sdk-cpp` generated backend (`dummy_backend.hpp` + `CborListSource`),
// verifying every AD-2 / §1A / §1C.2 / BC-C3 invariant.

#include "LogosFileStream.h"
#include "LogosIntent.h"
#include "LogosIntentRouter.h"
#include "LogosQmlBridge.h"
#include "QmlSandbox.h"

#include <logos/qt/app_route_session.hpp>
#include <logos/qt/cbor_list_model.hpp>
#include <logos/qt/cbor_variant.hpp>
#include <logos/qt/contract_desc.hpp>
#include <logos/qt/dynamic_replica.hpp>
#include <logos/qt/executor.hpp>
#include <logos/sdk/cbor.hpp>
#include <logos/sdk/codec.hpp>
#include <logos/view/cbor_list_source.hpp>

#include "dummy_backend.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMetaMethod>
#include <QMetaObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace logos::qt;
namespace cbor = ::logos::sdk::cbor;

namespace {

std::vector<std::uint8_t> readFileBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray ba = f.readAll();
    return std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ba.constData()),
                                     reinterpret_cast<const std::uint8_t*>(ba.constData()) + ba.size());
}

// Real C++20 dummy backend using `logos-sdk-cpp` generated types + `CborListSource<Item_row>`!
class DummyCppBackend {
public:
    explicit DummyCppBackend(std::shared_ptr<InProcessAppRouteSession> session)
        : session_(std::move(session)) {
        // Bind CborListSource directly to canonical CBOR delta publishing
        items_.bind_raw_publisher(
            [this](std::string_view ev_id, std::span<const std::uint8_t> bytes) -> logos::sdk::Result<void> {
                if (drop_next_delta_) {
                    drop_next_delta_ = false;
                    return {};  // Intentionally drop to test sequence-gap self-healing!
                }
                session_->emitEvent(ev_id, bytes);
                return {};
            },
            "dummy.items_delta_event");

        items_.reset({
            ::dummy::Item_row{1, "alpha", 100ULL},
            ::dummy::Item_row{2, "beta", 200ULL},
        });

        registerHandlers();
    }

    logos::view::CborListSource<::dummy::Item_row>& items() { return items_; }
    void setDropNextDelta(bool drop) { drop_next_delta_ = drop; }
    void setDenyNextEcho(bool deny) { deny_next_echo_ = deny; }

    void updateViewState(::dummy::Node_state st, std::uint32_t peers, std::uint64_t balance) {
        node_state_ = st;
        peer_count_ = peers;
        big_balance_ = balance;

        ::dummy::View_state_changed_event ev;
        ev.node_state = st;
        ev.peers_connected = peers;
        ev.big_balance = balance;
        auto enc = ::logos::sdk::encode(ev);
        Q_ASSERT(enc.has_value());
        session_->emitEvent("dummy.view_state_changed_event", *enc);
    }

    void emitAlert(std::string severity, std::string text) {
        ::dummy::Custom_alert_event ev;
        ev.severity = std::move(severity);
        ev.text = std::move(text);
        auto enc = ::logos::sdk::encode(ev);
        Q_ASSERT(enc.has_value());
        session_->emitEvent("dummy.custom_alert_event", *enc);
    }

    const std::string& lastUploadedFilename() const { return last_upload_filename_; }
    const std::vector<std::uint8_t>& lastUploadedBytes() const { return last_upload_bytes_; }

private:
    void registerHandlers() {
        session_->registerSyncHandler("get_view_state", [this](const InProcessAppRouteSession::CallContext&) {
            ::dummy::Get_view_state_response resp;
            resp.node_state = node_state_;
            resp.peers_connected = peer_count_;
            resp.big_balance = big_balance_;
            auto enc = ::logos::sdk::encode(resp);
            CallResult r;
            r.code = 0;
            r.payload_cbor = std::move(*enc);
            return r;
        });

        session_->registerSyncHandler("items_snapshot", [this](const InProcessAppRouteSession::CallContext& ctx) {
            auto req = ::logos::sdk::decode<::dummy::Items_snapshot_request>(ctx.params_cbor);
            const auto snap = items_.snapshot(req && req->offset ? *req->offset : 0,
                                              req && req->limit ? *req->limit : 0);
            ::dummy::Items_snapshot_response resp;
            resp.revision = snap.revision;
            resp.total = snap.total_count;
            resp.rows = snap.rows;
            auto enc = ::logos::sdk::encode(resp);
            CallResult r;
            r.code = 0;
            r.payload_cbor = std::move(*enc);
            return r;
        });

        session_->registerSyncHandler("echo_action", [this](const InProcessAppRouteSession::CallContext& ctx) {
            if (deny_next_echo_) {
                deny_next_echo_ = false;
                CallResult r;
                r.code = 4;  // LOGOS_ERR_NOT_AUTHORISED (Layer-1 ABI error)
                r.message = "capability denied";
                return r;
            }
            auto req = ::logos::sdk::decode<::dummy::Echo_action_request>(ctx.params_cbor);
            if (!req) {
                CallResult r;
                r.code = 2;
                r.message = "decode failed";
                return r;
            }
            ::dummy::Echo_action_response resp;
            if (req->fail_code && !req->fail_code->empty()) {
                ::dummy::Echo_action_response_AR_Map_failure fail_arm;
                fail_arm.failure.code = *req->fail_code;
                fail_arm.failure.message = "domain error for " + req->topic;
                resp.arm = std::move(fail_arm);
            } else {
                ::dummy::Echo_action_response_AR_Map_echoed_payload_size ok_arm;
                ok_arm.echoed = "echo:" + req->topic;
                ok_arm.payload_size = static_cast<std::uint32_t>(req->payload.size());
                resp.arm = std::move(ok_arm);
            }
            auto enc = ::logos::sdk::encode(resp);
            CallResult r;
            r.code = 0;
            r.payload_cbor = std::move(*enc);
            return r;
        });

        // Async worker-thread handler emitting invocation-scoped `publish_scoped` progress events!
        session_->registerHandler("stream_task", [](InProcessAppRouteSession::CallContext ctx) {
            auto req = ::logos::sdk::decode<::dummy::Stream_task_request>(ctx.params_cbor);
            const std::uint32_t steps = req ? req->steps : 0;
            std::thread([ctx = std::move(ctx), steps]() mutable {
                for (std::uint32_t s = 1; s <= steps; ++s) {
                    if (ctx.cancelled->load(std::memory_order_acquire)) {
                        CallResult r;
                        r.code = 9;
                        r.message = "cancelled";
                        ctx.complete(std::move(r));
                        return;
                    }
                    ::dummy::Task_progress_event pev;
                    pev.step = s;
                    pev.total = steps;
                    auto penc = ::logos::sdk::encode(pev);
                    ctx.publish_scoped("dummy.task_progress_event", *penc);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                ::dummy::Stream_task_response resp;
                resp.done_steps = steps;
                auto enc = ::logos::sdk::encode(resp);
                CallResult r;
                r.code = 0;
                r.payload_cbor = std::move(*enc);
                ctx.complete(std::move(r));
            }).detach();
        });

        // Chunked Powerbox upload handlers
        session_->registerSyncHandler("upload_init", [this](const InProcessAppRouteSession::CallContext& ctx) {
            auto req = ::logos::sdk::decode<::dummy::Upload_init_request>(ctx.params_cbor);
            last_upload_filename_ = req ? req->filename : "";
            last_upload_bytes_.clear();
            ::dummy::Upload_init_response resp;
            resp.session = "sess-42";
            auto enc = ::logos::sdk::encode(resp);
            CallResult r;
            r.code = 0;
            r.payload_cbor = std::move(*enc);
            return r;
        });

        session_->registerSyncHandler("upload_chunk", [this](const InProcessAppRouteSession::CallContext& ctx) {
            auto req = ::logos::sdk::decode<::dummy::Upload_chunk_request>(ctx.params_cbor);
            const std::uint32_t n = req ? static_cast<std::uint32_t>(req->data.size()) : 0;
            if (req) {
                last_upload_bytes_.insert(last_upload_bytes_.end(), req->data.begin(), req->data.end());
            }
            ::dummy::Upload_chunk_response resp;
            resp.accepted = n;
            auto enc = ::logos::sdk::encode(resp);
            CallResult r;
            r.code = 0;
            r.payload_cbor = std::move(*enc);
            return r;
        });

        session_->registerSyncHandler("upload_finalize", [this](const InProcessAppRouteSession::CallContext&) {
            ::dummy::Upload_finalize_response resp;
            resp.total_bytes = static_cast<std::uint32_t>(last_upload_bytes_.size());
            resp.filename = last_upload_filename_;
            auto enc = ::logos::sdk::encode(resp);
            CallResult r;
            r.code = 0;
            r.payload_cbor = std::move(*enc);
            return r;
        });
    }

    std::shared_ptr<InProcessAppRouteSession> session_;
    logos::view::CborListSource<::dummy::Item_row> items_;
    ::dummy::Node_state node_state_ = ::dummy::Node_state::Running;
    std::uint32_t peer_count_ = 7;
    std::uint64_t big_balance_ = 18446744073709551000ULL;  // > 2^53 - 1 precision test!
    bool drop_next_delta_ = false;
    bool deny_next_echo_ = false;
    std::string last_upload_filename_;
    std::vector<std::uint8_t> last_upload_bytes_;
};

class TestIntentRouter final : public LogosIntentRouter {
public:
    void routeIntent(LogosQmlBridge* from,
                     const QString& requestId,
                     const QString& intent,
                     const QVariantMap& params) override {
        last_intent = intent;
        last_params = params;
        QVariantMap data;
        data.insert(QStringLiteral("echoed_intent"), intent);
        data.insert(QStringLiteral("fileToken"), QStringLiteral("tok-001"));
        from->deliverIntentResult(requestId, logos::intent::makeEnvelope(true, data, QString()));
    }

    void routeIntentResponse(LogosQmlBridge*, const QString&, bool, const QVariant&, const QString&) override {}
    void intentsAbandoned(LogosQmlBridge*, const QStringList& ids) override { abandoned_count += ids.size(); }
    void bridgeDestroyed(LogosQmlBridge*) override { destroyed_notified = true; }

    QString last_intent;
    QVariantMap last_params;
    int abandoned_count = 0;
    bool destroyed_notified = false;
};

}  // namespace

class TestQmlBridgeV2 : public QObject {
    Q_OBJECT

private slots:
    void testQtMainExecutorCrossThreadAndClose() {
        QObject anchor;
        QtMainExecutor exec(&anchor);
        QVERIFY(exec.runs_on_this_thread());

        std::atomic<bool> ran_on_gui{false};
        std::thread worker([&]() {
            QVERIFY(!exec.runs_on_this_thread());
            const bool posted = exec.post(::logos::sdk::Closure([&]() {
                ran_on_gui.store(QThread::currentThread() == anchor.thread(), std::memory_order_release);
            }));
            QVERIFY(posted);
        });
        worker.join();
        QTRY_VERIFY_WITH_TIMEOUT(ran_on_gui.load(std::memory_order_acquire), 2000);

        // Closing refuses later posts and drops the closure on the calling thread (G440)
        exec.close();
        bool destroyed_inline = false;
        struct DropFlag {
            bool* flag;
            ~DropFlag() { *flag = true; }
        };
        auto guard = std::make_shared<DropFlag>(DropFlag{&destroyed_inline});
        bool accepted = exec.post(::logos::sdk::Closure([g = std::move(guard)]() {}));
        QVERIFY(!accepted);
        QVERIFY(destroyed_inline);
    }

    void testCborVariantCodecPrecisionAndRules() {
        // 1. uint64 precision guard (> 2^53 - 1 becomes decimal string; <= 2^53 - 1 stays number)
        auto small = CborVariantCodec::fromCbor(cbor::Value::uint(kMaxSafeJsInteger));
        QVERIFY(small.has_value());
        QCOMPARE(small->toLongLong(), static_cast<qlonglong>(kMaxSafeJsInteger));

        constexpr std::uint64_t kBig = 18446744073709551000ULL;
        auto big = CborVariantCodec::fromCbor(cbor::Value::uint(kBig));
        QVERIFY(big.has_value());
        QCOMPARE(big->typeId(), QMetaType::QString);
        QCOMPARE(big->toString(), QStringLiteral("18446744073709551000"));

        // 2. Float rejection (IFC §1.7)
        auto flt = CborVariantCodec::toCbor(QVariant(3.14));
        QVERIFY(!flt.has_value());

        // 3. Exact integral double succeeds
        auto exact_d = CborVariantCodec::toCbor(QVariant(42.0));
        QVERIFY(exact_d.has_value());
        QCOMPARE(exact_d->kind(), cbor::Kind::Uint);
        QCOMPARE(exact_d->arg(), 42ULL);

        // 4. Absent/null map values omitted in untyped map conversion
        QVariantMap m;
        m.insert(QStringLiteral("present"), 1);
        m.insert(QStringLiteral("absent"), QVariant());
        auto cm = CborVariantCodec::toCbor(m);
        QVERIFY(cm.has_value());
        QVERIFY(cm->find("present") != nullptr);
        QVERIFY(cm->find("absent") == nullptr);
    }

    void testEndToEndQmlSandboxBridgeAnd10kModelStress() {
        const QString lcnbdPath = QStringLiteral(TEST_DUMMY_LCNBD);
        const QString qmlDir = QStringLiteral(TEST_QML_DIR);
        const auto lcnbdBytes = readFileBytes(lcnbdPath);
        QVERIFY2(!lcnbdBytes.empty(), "missing dummy_backend.lcnbd");

        auto descRes = ContractDescription::parse_lcnbd(lcnbdBytes);
        QVERIFY2(descRes.has_value(), descRes ? "" : descRes.error().c_str());
        auto desc = *descRes;
        QCOMPARE(QString::fromStdString(desc->module_name), QStringLiteral("dummy_backend"));
        QVERIFY(desc->view_state.present);
        QVERIFY(desc->find_model("items") != nullptr);

        auto session = std::make_shared<InProcessAppRouteSession>();
        DummyCppBackend backend(session);

        LogosQmlBridge bridge;
        TestIntentRouter intentRouter;
        bridge.setIntentRouter(&intentRouter);

        // Host-side trust boundary: non-QML methods must NOT appear in staticMetaObject!
        const QMetaObject* mo = bridge.metaObject();
        QCOMPARE(mo->indexOfMethod("registerViewModule(QString)"), -1);
        QCOMPARE(mo->indexOfMethod("setIntentRouter(LogosIntentRouter*)"), -1);
        QCOMPARE(mo->indexOfMethod("setFileStreamProvider(logos::view::IFileStreamProvider*)"), -1);

        bridge.registerViewModule(QStringLiteral("dummy_backend"), session, desc, {QStringLiteral("items")});

        // 1. Prepare view module BEFORE QML load (race-free hydrate!)
        bool prepared = false;
        QString prepErr;
        bridge.prepareViewModule(QStringLiteral("dummy_backend"), 5000, [&](bool ok, const QString& err) {
            prepared = ok;
            prepErr = err;
        });
        QTRY_VERIFY_WITH_TIMEOUT(prepared, 3000);
        QVERIFY2(prepErr.isEmpty(), qPrintable(prepErr));
        QVERIFY(bridge.isViewModuleReady(QStringLiteral("dummy_backend")));

        // 2. Load Main.qml inside QmlSandbox
        QmlSandbox sandbox(&bridge);
        sandbox.setAppRootDir(qmlDir);
        QVERIFY(!sandbox.isUrlAllowed(QUrl(QStringLiteral("https://evil.example/a.qml"))));
        QVERIFY(!sandbox.isUrlAllowed(QUrl::fromLocalFile(QStringLiteral("/etc/passwd"))));
        QVERIFY(sandbox.isUrlAllowed(QUrl::fromLocalFile(qmlDir + QStringLiteral("/Main.qml"))));

        QString loadErr;
        QVERIFY2(sandbox.loadFile(qmlDir + QStringLiteral("/Main.qml"), &loadErr), qPrintable(loadErr));
        QObject* root = sandbox.rootObject();
        QVERIFY(root != nullptr);

        // Replay ready state to freshly loaded QML Connections
        bridge.replayViewModuleState();
        QVERIFY(root->property("readyNotified").toBool());

        // 3. Verify reactive Q_PROPERTYs (camelCase, snake_case, uint64 > 2^53-1 decimal string, enums)
        QCOMPARE(root->property("boundNodeState").toString(), QStringLiteral("running"));
        QCOMPARE(root->property("boundPeersConnected").toInt(), 7);
        QCOMPARE(root->property("boundPeersConnectedSnake").toInt(), 7);
        QCOMPARE(root->property("boundBigBalance").toString(), QStringLiteral("18446744073709551000"));
        QCOMPARE(root->property("enumRunningVal").toString(), QStringLiteral("running"));
        QCOMPARE(root->property("boundModelCount").toInt(), 2);

        // Live push via view_state_changed_event updates QML bindings immediately!
        backend.updateViewState(::dummy::Node_state::Error, 42, 18446744073709551615ULL);
        QTRY_COMPARE_WITH_TIMEOUT(root->property("boundPeersConnected").toInt(), 42, 2000);
        QCOMPARE(root->property("boundPeersConnectedSnake").toInt(), 42);
        QCOMPARE(root->property("boundNodeState").toString(), QStringLiteral("error"));
        QCOMPARE(root->property("boundBigBalance").toString(), QStringLiteral("18446744073709551615"));

        // 4. logos.watch() with positional args + "0x..." hex bstr input
        QVERIFY(QMetaObject::invokeMethod(root, "callWatchPositional",
                                          Q_ARG(QVariant, QStringLiteral("/chat/1")),
                                          Q_ARG(QVariant, QStringLiteral("0xdeadbeef"))));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("lastOk").isValid() && !root->property("lastOk").isNull(), 2000);
        {
            const QVariantMap okMap = root->property("lastOk").toMap();
            QCOMPARE(okMap.value(QStringLiteral("echoed")).toString(), QStringLiteral("echo:/chat/1"));
            QCOMPARE(okMap.value(QStringLiteral("payload_size")).toInt(), 4);
        }

        // 5. JS .then() Promise with named-map args & Layer-2 domain failure unwrapping
        QVERIFY(QMetaObject::invokeMethod(root, "callPromiseNamed",
                                          Q_ARG(QVariant, QStringLiteral("/chat/2")),
                                          Q_ARG(QVariant, QStringLiteral("0x0102")),
                                          Q_ARG(QVariant, QStringLiteral("quota_exceeded"))));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("lastErr").isValid() && !root->property("lastErr").isNull(), 2000);
        {
            const QVariantMap errMap = root->property("lastErr").toMap();
            QCOMPARE(errMap.value(QStringLiteral("kind")).toString(), QStringLiteral("domain"));
            QCOMPARE(errMap.value(QStringLiteral("code")).toString(), QStringLiteral("quota_exceeded"));
        }

        // 6. Layer-1 ABI error (NOT_AUTHORISED)
        backend.setDenyNextEcho(true);
        QVERIFY(QMetaObject::invokeMethod(root, "callWatchPositional",
                                          Q_ARG(QVariant, QStringLiteral("/chat/3")),
                                          Q_ARG(QVariant, QStringLiteral("0xaa"))));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("lastErr").isValid() && !root->property("lastErr").isNull(), 2000);
        {
            const QVariantMap errMap = root->property("lastErr").toMap();
            QCOMPARE(errMap.value(QStringLiteral("kind")).toString(), QStringLiteral("runtime"));
            QCOMPARE(errMap.value(QStringLiteral("code")).toString(), QStringLiteral("NOT_AUTHORISED"));
            QCOMPARE(errMap.value(QStringLiteral("code_num")).toInt(), 4);
        }

        // 7. Pre-flight schema validation error & IFC §1.7 float rejection
        QVERIFY(QMetaObject::invokeMethod(root, "callSchemaInvalid"));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("lastErr").isValid() && !root->property("lastErr").isNull(), 2000);
        QCOMPARE(root->property("lastErr").toMap().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("schema"));

        QVERIFY(QMetaObject::invokeMethod(root, "callFloatRejected"));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("lastErr").isValid() && !root->property("lastErr").isNull(), 2000);
        QCOMPARE(root->property("lastErr").toMap().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("schema"));

        // 8. publish_scoped per-call progress delivery on worker thread
        QVERIFY(QMetaObject::invokeMethod(root, "callStreamWithProgress", Q_ARG(QVariant, 4)));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("lastOk").isValid() && !root->property("lastOk").isNull(), 3000);
        QCOMPARE(root->property("lastOk").toMap().value(QStringLiteral("done_steps")).toInt(), 4);
        QCOMPARE(root->property("progressLog").toList().size(), 4);
        QCOMPARE(root->property("progressLog").toList().last().toMap().value(QStringLiteral("step")).toInt(), 4);

        // 9. Connections { target: backend; function onCustomAlert(ev) } lazy subscription
        QVERIFY(session->activeSubscriptionCount("dummy.custom_alert_event") >= 1);
        backend.emitAlert("warn", "disk-low");
        QTRY_COMPARE_WITH_TIMEOUT(root->property("alertLog").toList().size(), 1, 2000);
        QCOMPARE(root->property("alertLog").toList().first().toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("disk-low"));

        // 10. 10,000-row ListModel stress test (reset + insert + update + remove + 60Hz coalescing + gap recovery!)
        auto* listModel = qobject_cast<CborListModel*>(bridge.model(QStringLiteral("dummy_backend"),
                                                                    QStringLiteral("items"), true));
        QVERIFY(listModel != nullptr);
        {
            std::vector<::dummy::Item_row> bigRows;
            bigRows.reserve(10000);
            for (std::uint32_t i = 0; i < 10000; ++i) {
                bigRows.push_back(::dummy::Item_row{i, "row-" + std::to_string(i), 1000ULL + i});
            }
            backend.items().reset(std::move(bigRows));
            // Burst of contiguous inserts, an update, and a remove inside one 16ms frame
            backend.items().push_back(::dummy::Item_row{10000, "row-10000", 11000ULL});
            backend.items().push_back(::dummy::Item_row{10001, "row-10001", 11001ULL});
            backend.items().update(5000, ::dummy::Item_row{5000, "row-5000-edited", 99999ULL}, {"label", "score"});
            backend.items().remove(0, 2);  // total = 10000 rows again
        }
        QTRY_COMPARE_WITH_TIMEOUT(listModel->revision(), static_cast<quint64>(backend.items().revision()), 3000);
        QCOMPARE(listModel->rowCount(), 10000);
        QCOMPARE(root->property("boundModelCount").toInt(), 10000);
        // Row 0 is now old index 2 ("row-2"), row 4998 is edited row 5000, last row is 10001
        QCOMPARE(listModel->get(0).value(QStringLiteral("label")).toString(), QStringLiteral("row-2"));
        QCOMPARE(listModel->get(4998).value(QStringLiteral("label")).toString(), QStringLiteral("row-5000-edited"));
        QCOMPARE(listModel->get(9999).value(QStringLiteral("id")).toInt(), 10001);

        // Sequence-gap self-healing: drop one delta, then emit the next -> model detects prev_revision != rev
        // and automatically requests a fresh snapshot!
        QSignalSpy gapSpy(listModel, &CborListModel::gapRecoveryTriggered);
        backend.setDropNextDelta(true);
        backend.items().push_back(::dummy::Item_row{20000, "dropped-delta-row", 20000ULL});
        backend.items().push_back(::dummy::Item_row{20001, "post-gap-row", 20001ULL});
        QTRY_COMPARE_WITH_TIMEOUT(listModel->rowCount(), 10002, 3000);
        QVERIFY(gapSpy.count() >= 1);
        QVERIFY(listModel->gapRecoveryCount() >= 1);
        QCOMPARE(listModel->get(10000).value(QStringLiteral("label")).toString(), QStringLiteral("dropped-delta-row"));
        QCOMPARE(listModel->get(10001).value(QStringLiteral("label")).toString(), QStringLiteral("post-gap-row"));

        // 11. Intent brokering (`logos.request`)
        const QVariantMap intentParams{{QStringLiteral("filter"), QStringLiteral("*.bin")}};
        QVERIFY(QMetaObject::invokeMethod(root, "callIntent",
                                          Q_ARG(QVariant, QStringLiteral("shell.pick_file")),
                                          Q_ARG(QVariant, QVariant(intentParams))));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("intentResult").isValid() && !root->property("intentResult").isNull(),
                                 2000);
        {
            const QVariantMap res = root->property("intentResult").toMap();
            QCOMPARE(res.value(QStringLiteral("ok")).toBool(), true);
            QCOMPARE(res.value(QStringLiteral("data")).toMap().value(QStringLiteral("fileToken")).toString(),
                     QStringLiteral("tok-001"));
        }

        // 12. Chunked Powerbox file stream upload (`logos.streamUpload`) — 3,000 bytes across 3 chunks!
        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QString samplePath = tmpDir.filePath(QStringLiteral("sample.bin"));
        QByteArray filePayload(3000, '\0');
        for (int i = 0; i < filePayload.size(); ++i) filePayload[i] = static_cast<char>((i * 31) & 0xff);
        {
            QFile f(samplePath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(filePayload), filePayload.size());
        }
        logos::view::LocalFileStreamProvider fsProvider;
        fsProvider.registerToken(QStringLiteral("tok-001"), samplePath);
        bridge.setFileStreamProvider(&fsProvider);

        QVERIFY(QMetaObject::invokeMethod(root, "callStreamUpload", Q_ARG(QVariant, QStringLiteral("tok-001"))));
        QTRY_VERIFY_WITH_TIMEOUT(root->property("uploadResult").isValid() && !root->property("uploadResult").isNull(),
                                 3000);
        QCOMPARE(root->property("uploadResult").toMap().value(QStringLiteral("total_bytes")).toInt(), 3000);
        QCOMPARE(root->property("uploadProgressLog").toList().size(), 3);
        QCOMPARE(QString::fromStdString(backend.lastUploadedFilename()), QStringLiteral("sample.bin"));
        QCOMPARE(static_cast<qsizetype>(backend.lastUploadedBytes().size()), filePayload.size());
        QVERIFY(std::memcmp(backend.lastUploadedBytes().data(), filePayload.constData(),
                            static_cast<std::size_t>(filePayload.size())) == 0);

        // 13. Hot-reload generation cancellation safety
        QVERIFY(QMetaObject::invokeMethod(root, "callStreamWithProgress", Q_ARG(QVariant, 20)));
        QVERIFY2(sandbox.reload(&loadErr), qPrintable(loadErr));
        QVERIFY(session->cancelledCallCount() >= 1);

        // 14. Backend crash signal propagation
        session->simulateSessionEnded(11, "simulated backend crash");
        QTRY_VERIFY_WITH_TIMEOUT(sandbox.rootObject()->property("crashedNotified").toBool(), 2000);
        QVERIFY(!bridge.isViewModuleReady(QStringLiteral("dummy_backend")));
    }
};

QTEST_MAIN(TestQmlBridgeV2)
#include "tst_qml_bridge_v2.moc"
