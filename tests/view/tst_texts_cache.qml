// TextsCache over a plain ListModel, for the list changes Logos.Testing's FakeBackend does not make
// (it changes a list only by a new snapshot, a reset): rows inserted, a row's revision updated, rows
// removed, an answer arriving after its row went, and the asks' batches [G1035; Fable A2, A3, A5].
import QtQuick
import QtTest
import "../../src/qml"

TestCase {
    id: test
    name: "TextsCache"

    // What the fake backend holds: key -> text. A key not here is left out of an answer [Fable A5].
    property var source: ({})
    // Each ask's keys, in order.
    property var asks: []
    // While set, asks wait in `pending` until answerPending().
    property bool holding: false
    property var pending: []

    ListModel {
        id: rows
    }
    ListModel {
        id: otherRows
    }

    TextsCache {
        id: cache
        model: rows
        keyRole: "conversationId"
        revisionRole: "textsRevision"
        ask: (scope, keys) => {
            test.asks.push(keys.slice());
            return new Promise(resolve => {
                const answer = () => resolve(keys.filter(k => k in test.source).map(k => [k, test.source[k]]));
                if (test.holding)
                    test.pending.push(answer);
                else
                    answer();
            });
        }
        entries: answer => answer
    }

    TextsCache {
        id: scoped
        model: rows
        keyRole: "conversationId"
        scoped: true
        ask: (scope, keys) => {
            test.asks.push([scope].concat(keys));
            return Promise.resolve(keys.map(k => [k, scope + ":" + k]));
        }
        entries: answer => answer
    }

    function answerPending() {
        const p = test.pending;
        test.pending = [];
        for (const answer of p)
            answer();
    }

    function row(id, revision) {
        return {
            conversationId: id,
            textsRevision: revision || "1"
        };
    }

    function init() {
        test.holding = false;
        test.pending = [];
        rows.clear();
        test.source = {};
        wait(10);   // the sync the clear asked for runs
        test.asks = [];
    }

    function test_insertedRowsAreAskedTogether() {
        test.source = {
            a: "text a",
            b: "text b"
        };
        rows.append(row("a"));
        rows.append(row("b"));
        tryVerify(() => cache.has("a") && cache.has("b"));
        compare(cache.value("a"), "text a");
        compare(test.asks, [["a", "b"]]);
    }

    function test_aKeyLeftOutStaysOut() {
        test.source = {
            a: "text a"
        };
        rows.append(row("a"));
        rows.append(row("c"));
        tryVerify(() => cache.has("a"));
        wait(20);
        verify(!cache.has("c"));
        compare(cache.value("c"), undefined);
        compare(test.asks.length, 1, "a key left out is not asked again while its row stays as it is");
    }

    // [Fable A3]
    function test_aRemovedRowTakesItsText() {
        test.source = {
            a: "text a",
            b: "text b"
        };
        rows.append(row("a"));
        rows.append(row("b"));
        tryVerify(() => cache.has("a") && cache.has("b"));
        rows.remove(0);
        tryVerify(() => !cache.has("a"));
        verify(cache.has("b"));
        compare(cache.size(), 1);
    }

    // [Fable A3] An answer that arrives after its row went is not kept.
    function test_anAnswerAfterItsRowWentIsDropped() {
        test.source = {
            a: "text a"
        };
        test.holding = true;
        rows.append(row("a"));
        tryVerify(() => test.pending.length === 1);
        rows.remove(0);
        wait(10);
        answerPending();
        wait(20);
        verify(!cache.has("a"));
        compare(cache.size(), 0);
    }

    // [Fable A2] The revision moves: that row's text is asked again, and the new one replaces it.
    function test_aMovedRevisionAsksAgain() {
        test.source = {
            a: "old a",
            b: "text b"
        };
        rows.append(row("a"));
        rows.append(row("b"));
        tryVerify(() => cache.has("a") && cache.has("b"));
        test.asks = [];
        test.source = {
            a: "new a",
            b: "text b"
        };
        rows.setProperty(0, "textsRevision", "2");
        tryVerify(() => cache.value("a") === "new a");
        compare(test.asks, [["a"]]);
        compare(cache.value("b"), "text b");
    }

    // [Fable A3] A new list is a reset: the map is cleared and the new rows asked.
    function test_aNewListClearsTheMap() {
        test.source = {
            a: "text a",
            x: "text x"
        };
        rows.append(row("a"));
        tryVerify(() => cache.has("a"));
        otherRows.clear();
        otherRows.append(row("x"));
        cache.model = otherRows;
        verify(!cache.has("a"));
        tryVerify(() => cache.has("x"));
        compare(cache.size(), 1);
        cache.model = rows;
        verify(!cache.has("x"));
        tryVerify(() => cache.has("a"));
    }

    // [G1035] 1 to 64 keys an ask.
    function test_asksHoldAtMost64Keys() {
        for (let i = 0; i < 130; ++i)
            rows.append(row("k" + i));
        tryVerify(() => test.asks.length === 3);
        compare(test.asks.map(keys => keys.length), [64, 64, 2]);
    }

    // A scoped cache asks nothing without a scope, and starts over in a new one.
    function test_scope() {
        rows.append(row("a"));
        wait(20);
        compare(scoped.size(), 0);
        verify(!test.asks.some(a => a[0] === ""));
        scoped.scope = "s1";
        tryVerify(() => scoped.value("a") === "s1:a");
        scoped.scope = "s2";
        verify(!scoped.has("a"), "the previous scope's text is not kept");
        tryVerify(() => scoped.value("a") === "s2:a");
        scoped.scope = "";
        compare(scoped.size(), 0);
    }
}
