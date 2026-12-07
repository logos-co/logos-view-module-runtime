# logos-view-module-runtime (v2 — `logos-core-nim`)

Host-shell Qt6 / QML view runtime and incubated `logos::qt` (`LogosSdkQt::qt`) SDK for **Logos Basecamp** running on `logos-core-nim`.

## Architecture (`AD-2`, `§1A`, `§1C.2`, `IFC-0553`)

- **Strict Host-Shell Isolation:** Links `Qt6::Core`, `Qt6::Qml`, `Qt6::Quick`, `Qt6::Network`, and `LogosSdk::sdk` (`logos-sdk-cpp`). **Zero `Qt6::RemoteObjects`, zero legacy `LogosAPI`, zero `ui-host`.** Never linked into sandboxed `<app>_backend` module binaries.
- **Incubated `qt-sdk/` (`LogosSdkQt::qt`, namespace `logos::qt`):** Self-contained Qt6 consumer SDK designed for verbatim extraction to `logos-co/logos-sdk-qt`:
  - `logos::qt::ContractDescription`: Pure C++20 `.lcnbd` (`logos-binding-description` v1) parser and live `logos::sdk::schema::Document` builder.
  - `logos::qt::IAppRouteSession` & `InProcessAppRouteSession`: Transport-agnostic route seam (`Mode T2` `basecamp.sock` vs `Mode T1` in-process / tests).
  - `logos::qt::QtMainExecutor`: `logos::sdk::Executor` marshaling completions onto the Qt GUI thread via `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`.
  - `logos::qt::CborVariantCodec`: Deterministic schema-guided `cbor::Value` <-> `QVariant`/`QJSValue` codec enforcing `uint64`/`int64 > 2^53 - 1` decimal string precision, `"0x..."` hex `bstr` input, `undefined`/`null` -> absent optional field, and `IFC §1.7` float rejection.
  - `logos::qt::DynamicReplica` (`LogosCborReplica`) & `LogosPendingCall`: Runtime `QMetaObjectBuilder` synthesizing `camelCase` + `snake_case` reactive `Q_PROPERTY`s (`get_view_state` + `view_state_changed_event`), async method slots supporting both `logos.watch(...)` and JS `.then(ok, err)` Promises, pre-flight `schema::validate`, dual-layer ABI + domain `failure` unwrapping, `publish_scoped` per-call progress, lazy `Connections` event signals, and generation-stamped hot-reload/tab-close cancellation.
  - `logos::qt::CborListModel` (`LogosCborListModel`): `QAbstractListModel` over `lcn_ui_model.cddl` with `.lcnbd` role discovery, race-free subscribe-before-snapshot init, `prefetch`, `count`/`get(row)`, sequence-gap self-healing, and 16 ms (60 Hz) frame coalescing.
- **`tools/logos-qt-gen/`:** Standalone C++20 CLI (zero Qt dependency) converting `<stem>.lcnbd` into `.qmltypes` + `qmldir` for static `qmllint` checking (and optional typed C++/Qt6 client headers).
- **`LogosQmlBridge` v2 + `QmlSandbox` + `LogosIntent` + `LogosFileStream`:** Preserves Basecamp's QML idioms (`logos.module`, `logos.model`, `logos.watch`, `logos.request`, `logos.respond`, `logos.isViewModuleReady`, `viewModuleReadyChanged`, `viewModuleCrashed`) and adds `logos.streamUpload` Powerbox chunked file streaming for sandboxed UI backends.
