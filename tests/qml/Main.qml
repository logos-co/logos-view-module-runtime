import QtQuick

Item {
    id: root

    property var backend: logos.module("dummy_backend")
    property var itemsModel: logos.model("dummy_backend", "items", true)

    // Reactive Q_PROPERTY bindings (both camelCase and snake_case)
    property string boundNodeState: backend ? String(backend.nodeState) : ""
    property int boundPeersConnected: backend ? Number(backend.peersConnected) : -1
    property int boundPeersConnectedSnake: backend ? Number(backend.peers_connected) : -1
    property string boundBigBalance: backend ? String(backend.bigBalance) : ""
    property string enumRunningVal: backend && backend.NodeState ? String(backend.NodeState.Running) : ""
    property int boundModelCount: itemsModel ? itemsModel.count : -1

    // Observables verified from tst_qml_bridge_v2.cpp
    property var lastOk: null
    property var lastErr: null
    property var progressLog: []
    property var alertLog: []
    property var intentResult: null
    property var uploadResult: null
    property var uploadProgressLog: []
    property bool readyNotified: false
    property bool crashedNotified: false

    Connections {
        target: backend
        function onCustomAlert(ev) {
            var copy = root.alertLog.slice()
            copy.push(ev)
            root.alertLog = copy
        }
    }

    Connections {
        target: logos
        function onViewModuleReadyChanged(mod, ready) {
            if (mod === "dummy_backend" && ready) {
                root.readyNotified = true
            }
        }
        function onViewModuleCrashed(mod) {
            if (mod === "dummy_backend") {
                root.crashedNotified = true
            }
        }
    }

    function callWatchPositional(topic, hexPayload) {
        root.lastOk = null
        root.lastErr = null
        // Canonical .lcnbd field order: (fail_code [optional], payload, topic)
        logos.watch(
            backend.echoAction(undefined, hexPayload, topic),
            function(ok) { root.lastOk = ok },
            function(err) { root.lastErr = err }
        )
    }

    function callPromiseNamed(topic, hexPayload, failCode) {
        root.lastOk = null
        root.lastErr = null
        var params = { topic: topic, payload: hexPayload }
        if (failCode && failCode.length > 0) {
            params.fail_code = failCode
        }
        backend.echoAction(params).then(
            function(ok) { root.lastOk = ok },
            function(err) { root.lastErr = err }
        )
    }

    function callSchemaInvalid() {
        root.lastOk = null
        root.lastErr = null
        logos.watch(
            backend.echoAction(undefined, "not-hex", ""),
            function(ok) { root.lastOk = ok },
            function(err) { root.lastErr = err }
        )
    }

    function callFloatRejected() {
        root.lastOk = null
        root.lastErr = null
        backend.streamTask(1.5).then(
            function(ok) { root.lastOk = ok },
            function(err) { root.lastErr = err }
        )
    }

    function callStreamWithProgress(steps) {
        root.lastOk = null
        root.lastErr = null
        root.progressLog = []
        logos.watch(
            backend.streamTask(steps),
            function(ok) { root.lastOk = ok },
            function(err) { root.lastErr = err },
            function(prog, evName) {
                var copy = root.progressLog.slice()
                copy.push({ step: prog.step, total: prog.total, event: evName })
                root.progressLog = copy
            }
        )
    }

    function callIntent(intentName, params) {
        root.intentResult = null
        logos.request(intentName, params, function(res) {
            root.intentResult = res
        })
    }

    function callStreamUpload(fileToken) {
        root.uploadResult = null
        root.lastErr = null
        root.uploadProgressLog = []
        logos.streamUpload(
            fileToken,
            "dummy_backend",
            { chunkSize: 1024 },
            function(ok) { root.uploadResult = ok },
            function(err) { root.lastErr = err },
            function(prog) {
                var copy = root.uploadProgressLog.slice()
                copy.push(prog)
                root.uploadProgressLog = copy
            }
        )
    }

    function getModelRow(idx) {
        return itemsModel.get(idx)
    }
}
