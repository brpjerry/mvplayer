import QtQuick

// What is picked in a list for a batch edit of tags; the albums, the videos
// and the queue have one each. Ctrl+click picks a row or lets it go,
// Shift+click picks the range from the last one picked (the anchor) to the
// row, and Ctrl+Shift+click adds that range to what is picked. The picks and
// the anchor are items, not row numbers: the list may be sorted, filtered or
// added to between two clicks.
QtObject {
    id: root

    // The list's side: what a pick of a row holds (null: a row that cannot
    // be picked), a pick's key, and the row a key is on now (-1: not on show).
    property var pickOf: row => null
    property var keyOf: pick => pick
    property var rowOf: key => -1

    property var items: []
    readonly property var keys: new Set(items.map(p => root.keyOf(p)))
    property var anchor: null // a key; null whenever nothing is picked

    function has(key) { return keys.has(key) }
    function clear() {
        items = []
        anchor = null
    }

    // A left click on a row with these modifiers held. False: a plain click,
    // which lets the picks go and is the list's to act on.
    function click(row, modifiers) {
        if (modifiers & Qt.ShiftModifier)
            pickRange(row, (modifiers & Qt.ControlModifier) !== 0)
        else if (modifiers & Qt.ControlModifier)
            toggle(row)
        else {
            clear()
            return false
        }
        return true
    }
    function toggle(row) {
        const pick = pickOf(row)
        if (pick === null)
            return
        const key = keyOf(pick)
        items = has(key) ? items.filter(p => keyOf(p) !== key) : items.concat([pick])
        anchor = items.length > 0 ? key : null
    }
    function pickRange(row, add) {
        if (row < 0) // a card on its way out of the list
            return
        const anchorRow = anchor === null ? -1 : rowOf(anchor)
        const from = anchorRow < 0 ? row : anchorRow
        const range = []
        for (let i = Math.min(from, row); i <= Math.max(from, row); i++) {
            const pick = pickOf(i)
            if (pick !== null)
                range.push(pick)
        }
        // A row that cannot be picked, clicked on its own: nothing changes.
        if (range.length === 0)
            return
        if (anchorRow < 0)
            anchor = keyOf(range[0])
        items = add ? items.concat(range.filter(p => !has(keyOf(p)))) : range
    }
}
