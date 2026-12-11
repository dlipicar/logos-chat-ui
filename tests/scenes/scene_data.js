.pragma library
.import "../view/chat_fixture.js" as Fixture

// The scenes' people, rows and texts, as chat_ui_backend gives them [G1035]: a row carries no text a
// person wrote; a conversation's name, description and preview and a message's text come from the
// two `_to_show` methods. A direct conversation's title is its peer's published name (peerName).
// The same conversations as the screenshot scenes these replace.

const me = {
    address: "4be1c07a9d22f0e8b5a6c3d7e9f0a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2",
    label: "4be1c07a",
    initials: "4b"
};
const newcomer = {
    address: "0fa3867b89b7e34d40123456789abcdef0123456789abcd77013cb70f90dc3cb",
    label: "0fa3867b",
    initials: "0f"
};
const saro = {
    address: "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f9",
    label: "a1b2c3d4",
    initials: "a1",
    name: "Saro"
};
const raya = {
    address: "0b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f9a",
    label: "0b2c3d4e",
    initials: "0b",
    name: "Raya"
};
const pax = {
    address: "f6e5d4c3b2a1908172635445362718f6e5d4c3b2a1908172635445362718f6e5",
    label: "f6e5d4c3",
    initials: "f6",
    name: "Pax"
};

const statusInitialising = 1;
const statusOnline = 2;
const statusOffline = 4;

// The view state of an account: `who` is me or newcomer.
function account(who, over) {
    const s = {
        chatStatus: statusOnline,
        myAddress: who.address,
        myLabel: who.label,
        myInitials: who.initials
    };
    for (const k of Object.keys(over || {}))
        s[k] = over[k];
    return s;
}

// The state of an open direct conversation with `peer`.
function directOpen(id, peer, over) {
    const s = {
        currentConversationId: id,
        loadedConversationId: id,
        currentIsGroup: false,
        currentAvatarInitials: peer.initials,
        currentAvatarRamp: 1,
        currentPeerAddress: peer.address,
        currentPeerLabel: peer.label,
        currentPeerName: peer.name,
        numMembers: 2
    };
    for (const k of Object.keys(over || {}))
        s[k] = over[k];
    return s;
}

// The state of an open group.
function groupOpen(id, initials, ramp, over) {
    const s = {
        currentConversationId: id,
        loadedConversationId: id,
        currentIsGroup: true,
        currentAvatarInitials: initials,
        currentAvatarRamp: ramp
    };
    for (const k of Object.keys(over || {}))
        s[k] = over[k];
    return s;
}

function merged(a, b) {
    const s = {};
    for (const k of Object.keys(a))
        s[k] = a[k];
    for (const k of Object.keys(b))
        s[k] = b[k];
    return s;
}

// A direct conversation's row and texts.
function direct(id, peer, ramp, when, preview, over) {
    return {
        row: Fixture.conversation(id, merged({
            isGroup: false,
            avatarInitials: peer.initials,
            avatarRamp: ramp,
            lastActivityDisplay: when,
            peerLabel: peer.label,
            peerName: peer.name
        }, over || {})),
        texts: {
            conversationId: id,
            preview: preview
        }
    };
}

// A group's row and texts.
function group(id, name, description, ramp, when, preview, over) {
    return {
        row: Fixture.conversation(id, merged({
            isGroup: true,
            avatarInitials: id,
            avatarRamp: ramp,
            lastActivityDisplay: when
        }, over || {})),
        texts: {
            conversationId: id,
            displayName: name,
            description: description,
            preview: preview
        }
    };
}

// A message's row and text; seqs count up from the oldest, rows are newest first.
function msg(seq, from, content, time, day, over) {
    const mine = from === me;
    return {
        row: Fixture.message(seq, merged({
            sender: from.label,
            senderName: mine ? "" : from.name,
            avatarInitials: from.initials,
            avatarRamp: mine ? 0 : 1,
            isMe: mine,
            timeDisplay: time,
            dayLabel: day
        }, over || {})),
        texts: {
            seq: String(seq),
            content: content
        }
    };
}

function member(who, over) {
    return Fixture.member(who.address, merged({
        label: who.label,
        accountName: who === me ? "" : who.name,
        avatarInitials: who.initials,
        avatarRamp: 1,
        isSelf: who === me
    }, over || {}));
}

// Saro and Raya, Saro's thread a short exchange.
function twoDirect() {
    return {
        conversations: [direct("c1", saro, 1, "12:44", "Sounds good, talk soon"), direct("c2", raya, 1, "Mon", "Did the build go through?", {
                unreadTotal: 2
            })],
        messages: [msg(3, saro, "Sounds good, talk soon", "12:44", "Today"), msg(2, me, "I'll send the notes after lunch", "12:40", "Today"), msg(1, saro, "Hi, did the new theme land?", "12:31", "Today", {
                showDaySeparator: true
            })],
        members: [member(me), member(saro)]
    };
}

// Four conversations, the group Design Team's thread over two days, one member still to join.
function designTeam() {
    return {
        conversations: [direct("c1", saro, 1, "12:44", "Did you get a chance to look?", {
                unreadTotal: 3
            }), group("c2", "Design Team", "Design reviews and theme work, with a description long enough to be clamped to one line in the header", 3, "12:41", "You: Merged, thanks all"), group("c3", "A group whose name is far too long for one sidebar row", "", 1, "Yesterday", "Raya: the release notes are up for review, comments welcome before Friday", {
                unreadTotal: 128
            }), direct("c4", pax, 4, "Mon", "")],
        messages: [msg(6, me, "Merged, thanks all", "12:41", "Today"), msg(5, raya, "Pushed the fix, please review", "12:39", "Today", {
                sameSenderAsPrevious: true
            }), msg(4, raya, "Found the elide bug in the header", "12:38", "Today"), msg(3, saro, "Morning! Anyone looked at the facepile yet?", "09:02", "Today", {
                showDaySeparator: true
            }), msg(2, me, "See you tomorrow", "18:20", "Yesterday", {
                delivered: true
            }), msg(1, saro, "A longer message that wraps across several lines in the bubble, to show where the seventy-percent cap on a bubble's width lands and how the time sits under the last line.", "18:10", "Yesterday", {
                showDaySeparator: true
            })],
        members: [member(me), member(raya), member(saro), member(pax, {
                pending: true
            })]
    };
}

// This session's two conversations, and three kept from a previous one.
function history(messages) {
    return {
        conversations: [direct("c1", pax, 4, "14:02", "Here's my new address", {
                unreadTotal: 1
            }), group("c2", "Theme review", "", 3, "13:40", "Raya: the new tokens look right"), direct("c3", saro, 1, "Mon", "Sounds good, talk soon", {
                historyOnly: true
            }), group("c4", "Release crew", "Release planning for 0.3", 1, "12 Sep", "Raya: notes are up for review, comments welcome before Friday", {
                historyOnly: true
            }), direct("c5", raya, 1, "10 Sep", "Did the build go through?", {
                historyOnly: true
            })],
        messages: messages,
        members: []
    };
}

function rows(list) {
    return list.map(e => e.row);
}
function texts(list) {
    return list.map(e => e.texts);
}

// The debug data a GroupV3 group publishes: this account first, a member behind it, and one not
// heard from since joining.
function groupDebugData() {
    return JSON.stringify({
        epoch: 4,
        epochFingerprint: "a2434d2747f3f5c1",
        members: [
            {
                label: "4be1c07a",
                signer: "1233c4d1f0e2a9b8c7d6e5f4a3b2c1d0e9f8a7b6c5d4e3f2a1b0c9d8e7f6a5b4",
                sync: "synced",
                epoch: 4,
                epochFingerprint: "a2434d2747f3f5c1",
                isSelf: true
            },
            {
                label: "0b2c3d4e",
                signer: "52c9e1f0d2c3b4a5968778695a4b3c2d1e0f9a8b7c6d5e4f3a2b1c0d9e8f7a6b",
                sync: "behind",
                epoch: 3,
                epochFingerprint: "5e81c09b2a7d44e0",
                isSelf: false
            },
            {
                label: "a1b2c3d4",
                signer: "34e8a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e",
                sync: "unconfirmed",
                epoch: -1,
                epochFingerprint: "",
                isSelf: false
            }
        ],
        counts: [
            {
                sync: "synced",
                count: 1
            },
            {
                sync: "behind",
                count: 1
            },
            {
                sync: "unconfirmed",
                count: 1
            }
        ],
        json: "{}",
        readAt: "12:41:07"
    });
}
