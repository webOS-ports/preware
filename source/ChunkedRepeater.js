/*jslint sloppy: true */
/*global enyo */

//A Repeater for long lists (package lists, search results) that builds its
//rows as they are needed, like the original Preware's lists (Mojo's List
//widget draws only the rows near the screen): the first rows at once, more
//when the list is scrolled near the end of the rows built (moreIfNear, called
//from the scroller's onScroll). Building all rows of the List of Everything
//(hundreds) took over 3 seconds on a TouchPad, with the app frozen.
//
//Until all rows are built, getClientControls() returns fewer controls than
//count.
enyo.kind({
    name: "preware.ChunkedRepeater",
    kind: "enyo.Repeater",
    //rows built at first: more than a TouchPad screen holds
    firstRows: 30,
    //rows added at a time
    chunkRows: 30,
    built: 0,
    build: function () {
        this.buildFirst(this.firstRows);
    },
    buildFirst: function (rows) {
        this.destroyClientControls();
        this.built = 0;
        this.buildRows(Math.max(rows, this.firstRows));
        this.render();
        //a short list on a tall screen can't be scrolled, so no onScroll would
        //ever build the rest: fill the screen once it is laid out.
        enyo.asyncMethod(this, "fill");
    },
    //count rows again, with as many built as before: an open list keeps its
    //place (after an install or removal).
    rebuild: function (count) {
        var rows = this.built;
        this.count = count;
        this.buildFirst(rows);
    },
    buildRows: function (n) {
        var end = Math.min(this.count, this.built + n), c;
        while (this.built < end) {
            c = this.createComponent({kind: "enyo.OwnerProxy", index: this.built});
            c.createComponents(this.itemComponents);
            this.doSetupItem({index: this.built, item: c});
            this.built += 1;
        }
    },
    //adds rows while scroller (default: the one the rows are in) shows less
    //than three screens before the end of the rows built.
    //Measured on the page (getBoundingClientRect, which sees the touch
    //scrollers' transforms), not with scroller.getScrollBounds(): with touch
    //scrolling that stops the scroller, and this runs from its onScroll, so
    //every flick would stop at once.
    moreIfNear: function (scroller) {
        var node = this.hasNode(), view, remaining;
        scroller = scroller || this.scroller();
        view = scroller && scroller.hasNode();
        while (node && view && this.built < this.count) {
            //a hidden list (a column not shown) has no height: nothing to fill
            if (!view.clientHeight) {
                return;
            }
            remaining = node.getBoundingClientRect().bottom - view.getBoundingClientRect().bottom;
            if (remaining > 2 * view.clientHeight) {
                return;
            }
            this.addRows(this.chunkRows);
        }
    },
    //the scroller the rows are in.
    scroller: function () {
        var c = this.parent;
        while (c && !(c instanceof enyo.Scroller)) {
            c = c.parent;
        }
        return c;
    },
    fill: function () {
        if (!this.destroyed) {
            this.moreIfNear();
        }
    },
    //a column shown or resized (ColumnPanels): it may show more rows now.
    handleResize: function () {
        this.inherited(arguments);
        this.fill();
    },
    //the new rows go into the page as one piece of HTML: rendered one at a
    //time, each took longer as the list grew (seconds per few dozen rows on a
    //TouchPad).
    addRows: function (n) {
        var start = this.built, node = this.hasNode(), items, html = "", i,
            delegate = enyo.Control.renderDelegate;
        this.buildRows(n);
        if (node) {
            items = this.getClientControls();
            for (i = start; i < this.built; i += 1) {
                html += delegate.generateHtml(items[i]);
            }
            node.insertAdjacentHTML("beforeend", html);
            for (i = start; i < this.built; i += 1) {
                items[i].rendered();
            }
        }
    }
});
