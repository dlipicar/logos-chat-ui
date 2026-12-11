import QtQuick

// The texts of the rows one list holds, read through one of the backend's `_to_show` methods
// [G1035; Fable A1, U1; QML surface design §3.9] and kept in memory only while their rows are
// listed [Fable A3, C6]:
// - a key's text is asked when its row is inserted or the list resets, in batches of 1 to 64 keys;
// - it is asked again when the row's revision moves [Fable A2];
// - it is dropped when its row goes, and the whole map is cleared when the list resets [Fable A3];
// - a key the backend does not answer is left out [Fable A5].
// What this holds is shown, kept while shown and computed from, and goes back to the backend only
// through an `_as_typed` method [Fable W2]. Nothing of it goes to a file, a setting or a log.
QtObject {
    id: root

    // The list: a Backend model, or any list model with count and get(row).
    property var model: null
    // The row field that names a row's text, and the one that moves when the text changes. A message's
    // text never changes, so its cache has no revision field [IMPL].
    property string keyRole: ""
    property string revisionRole: ""
    // What the asks are made under, when the method takes one (the conversation the thread holds). A
    // new scope starts over as a reset does: a text of the previous one is not kept, and an answer
    // asked under it is dropped [IMPL]. With `scoped` set, nothing is asked while it is empty.
    property bool scoped: false
    property string scope: ""
    // ask(scope, keys): the `_to_show` call for 1 to 64 keys, a thenable.
    property var ask: null
    // entries(answer): the answer's texts as [[key, value], …].
    property var entries: null
    // Raised at every change of the map, so a binding that reads value() or has() follows it.
    property int version: 0

    readonly property int batchMax: 64

    property var _held: ({})      // key -> {value, revision}
    property var _asked: ({})     // key -> {scope, revision}, while its row is listed
    property int _generation: 0   // an answer asked before the last reset is dropped

    // The text held for a key, or undefined.
    function value(key: string): var {
        root.version;
        const held = root._held[key];
        return held === undefined ? undefined : held.value;
    }
    function has(key: string): bool {
        root.version;
        return root._held[key] !== undefined;
    }
    // How many keys hold a text.
    function size(): int {
        root.version;
        return Object.keys(root._held).length;
    }

    // The listed keys, each with its revision ("" without a revision field).
    function _listed() {
        const out = {};
        const list = root.model;
        if (!list || root.keyRole === "")
            return out;
        for (let i = 0; i < list.count; ++i) {
            const row = list.get(i);
            const key = String(row[root.keyRole] ?? "");
            if (key !== "")
                out[key] = root.revisionRole === "" ? "" : String(row[root.revisionRole] ?? "");
        }
        return out;
    }

    // Whether uint64 decimal text `a` is less than `b`.
    function _older(a: string, b: string): bool {
        return a.length !== b.length ? a.length < b.length : a < b;
    }

    // [Fable A3] A reset clears the map; the texts of the rows the list now holds are asked again.
    function _reset() {
        root._held = {};
        root._asked = {};
        root._generation += 1;
        root.version += 1;
        root._sync();
    }

    // Drops what no listed row names, and asks what a listed row lacks.
    function _sync() {
        const listed = root._listed();
        let dropped = false;
        for (const key of Object.keys(root._held)) {
            if (!(key in listed)) {
                delete root._held[key];
                dropped = true;
            }
        }
        for (const key of Object.keys(root._asked)) {
            if (!(key in listed))
                delete root._asked[key];
        }
        if (dropped)
            root.version += 1;
        if (!root.ask || !root.entries || (root.scoped && root.scope === ""))
            return;
        const wanted = [];
        for (const key of Object.keys(listed)) {
            const revision = listed[key];
            const held = root._held[key];
            if (held !== undefined && held.revision === revision)
                continue;
            const asked = root._asked[key];
            if (asked !== undefined && asked.scope === root.scope && asked.revision === revision)
                continue;
            wanted.push(key);
        }
        for (let i = 0; i < wanted.length; i += root.batchMax)
            root._askBatch(wanted.slice(i, i + root.batchMax), listed);
    }

    function _askBatch(keys, listed) {
        const scope = root.scope;
        const generation = root._generation;
        const revisions = {};
        for (const key of keys) {
            revisions[key] = listed[key];
            root._asked[key] = {
                scope: scope,
                revision: listed[key]
            };
        }
        const ask = root.ask;
        const call = ask(scope, keys);
        if (!call) {
            root._failed(scope, generation, revisions);
            return;
        }
        call.then(answer => root._take(scope, generation, revisions, answer), () => root._failed(scope, generation, revisions));
    }

    function _take(scope, generation, revisions, answer) {
        if (generation !== root._generation)
            return;
        const entries = root.entries;
        let changed = false;
        for (const entry of entries(answer)) {
            const key = String(entry[0]);
            const asked = root._asked[key];
            // Only a key this batch asked, whose row is still listed under the same scope.
            if (!(key in revisions) || asked === undefined || asked.scope !== scope)
                continue;
            const held = root._held[key];
            if (held !== undefined && root._older(revisions[key], held.revision))
                continue;
            root._held[key] = {
                value: entry[1],
                revision: revisions[key]
            };
            changed = true;
        }
        if (changed)
            root.version += 1;
    }

    // A batch that failed is asked again at the list's next change.
    function _failed(scope, generation, revisions) {
        if (generation !== root._generation)
            return;
        for (const key of Object.keys(revisions)) {
            const asked = root._asked[key];
            if (asked !== undefined && asked.scope === scope && asked.revision === revisions[key])
                delete root._asked[key];
        }
    }

    onModelChanged: root._reset()
    onScopeChanged: root._reset()
    onAskChanged: Qt.callLater(root._sync)
    Component.onCompleted: root._sync()

    // A batch of the list's changes is applied at once, so the sync runs after it: a row that moves
    // (removed and inserted in one batch) keeps its text [IMPL].
    property Connections _list: Connections {
        target: root.model
        ignoreUnknownSignals: true

        function onModelReset() {
            root._reset();
        }
        function onRowsInserted() {
            Qt.callLater(root._sync);
        }
        function onRowsRemoved() {
            Qt.callLater(root._sync);
        }
        function onRowsMoved() {
            Qt.callLater(root._sync);
        }
        function onDataChanged() {
            Qt.callLater(root._sync);
        }
        function onLayoutChanged() {
            Qt.callLater(root._sync);
        }
    }
}
