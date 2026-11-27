/*jslint sloppy: true */
/*global enyo, preware, console */

// The default feeds on LuneOS.
//
// On legacy webOS, legacy/pmPostInstall.script writes the default feeds when
// Preware 2 is installed. LuneOS does not run install scripts of app packages,
// so there Preware 2 adds the same feeds itself, through the package manager
// service, the first time it starts. It shows only these, see
// IPKGService.ownConfigs: the ones it added (preware2-*.conf) and the feeds
// LuneOS ships that are on this list, which it uses instead of adding them
// again.
//
// Keep this list in step with legacy/pmPostInstall.script. What it leaves out:
// - the architecture specific second lines of optware.conf and
//   webos-internals.conf (optware-armv7, ...): those feeds are built for the
//   ARM CPUs of the legacy devices, and a feed added through the service holds
//   one line only.
// - webos-patches and webos-kernels: they are published per legacy webOS
//   version, and have no LuneOS version (the script disables them for any
//   version it does not know).
enyo.singleton({
    name: "preware.LuneOSFeeds",
    feeds: [
        {config: "optware.conf", name: "optware", url: "http://ipkg.preware.net/feeds/optware/all", gzip: true},
        {config: "precentral-weboslives.conf", name: "precentral", url: "http://weboslives.eu/feeds/precentral", gzip: true},
        {config: "precentral-themes.conf", name: "precentral-themes", url: "http://ipkg.preware.net/feeds/precentral-themes", gzip: true},
        {config: "webos-internals.conf", name: "webosinternals", url: "http://ipkg.preware.net/feeds/webos-internals/all", gzip: true},
        {config: "woce.conf", name: "woce", url: "http://ipkg.preware.net/feeds/woce", gzip: true},
        {config: "modernize.conf", name: "modernize", url: "http://stacks.webosarchive.org/feeds/modernize/ipkgs", gzip: true}
    ],
    //feeds Preware 2 offered before and no longer does (see dropFeeds).
    //legacy/pmPostInstall.script removes the same ones on legacy webOS.
    droppedFeeds: [
        {name: "pivotce", url: "http://feed.pivotce.com"}
    ],

    //a feed URL without what doesn't tell feeds apart (http or https, a
    //trailing slash, case).
    feedKey: function (url) {
        return String(url).toLowerCase().replace(/^https?:\/\//, "").replace(/\/+$/, "");
    },
    //the default feed a feed URL belongs to (http or https), or undefined.
    defaultFeedFor: function (url) {
        var i;
        for (i = 0; i < this.feeds.length; i += 1) {
            if (this.feedKey(this.feeds[i].url) === this.feedKey(url)) {
                return this.feeds[i];
            }
        }
    },
    isDroppedFeed: function (url) {
        var key = this.feedKey(url);
        return this.droppedFeeds.some(function (f) {
            return this.feedKey(f.url) === key;
        }, this);
    },

    // Sets the default feeds up, once. Calls back with true when it changed
    // any: they have not been downloaded yet.
    setUp: function (callback) {
        if (preware.Platform.isLegacy) {
            callback(false);
            return;
        }
        this.dropFeeds(function () {
            if (preware.PrefCookie.get().luneosFeedsSetUp) {
                callback(false);
                return;
            }
            preware.IPKGService.list_configs(this.gotConfigs.bind(this, callback));
        }.bind(this));
    },

    // Once: the feeds no longer offered (droppedFeeds) go. One Preware 2 added
    // (preware2-*.conf) is deleted. One LuneOS ships is turned off: LuneOS
    // ships it off (pivotce.conf.disabled, from org.webosports.service.ipkg),
    // and Preware 2 turned it on as a default feed; the file is LuneOS's, so it
    // stays. Either way Preware 2 no longer shows it (IPKGService.ownConfigs).
    // Calls done when finished, also when it could not: then it tries again
    // at the next start.
    dropFeeds: function (done) {
        if (preware.PrefCookie.get().luneosFeedsDropped) {
            done();
            return;
        }
        preware.IPKGService.list_configs(function (payload) {
            var todo = [], prefix = preware.IPKGService.configPrefix;
            if (!payload || !payload.configs) {
                console.error("LuneOSFeeds: cannot list the feeds to drop, trying again at the next start: " + JSON.stringify(payload));
                done();
                return;
            }
            payload.configs.forEach(function (c) {
                //"src/gz <name> <url>"
                var line = String(c.contents || "").split("<br>")[0].split(" ");
                if (!this.isDroppedFeed(line[2] || "")) {
                    return;
                }
                if (c.config.indexOf(prefix) === 0) {
                    todo.push({file: c.config, name: line[1] || "feed", remove: true});
                } else if (c.enabled) {
                    todo.push({file: c.config});
                }
            }, this);
            this.dropNext(todo, 0, true, done);
        }.bind(this), true);
    },
    dropNext: function (todo, index, allDone, done) {
        var self = this, step = todo[index], finished = false,
            next = function (ok) {
                if (finished) {
                    return;
                }
                finished = true;
                self.dropNext(todo, index + 1, allDone && ok, done);
            };

        if (!step) {
            if (allDone) {
                preware.PrefCookie.put("luneosFeedsDropped", true);
            }
            done();
            return;
        }

        if (step.remove) {
            console.log("LuneOSFeeds: deleting " + step.file + ", a feed no longer offered");
            preware.IPKGService.deleteConfigFile(function (payload) {
                if (!payload || payload.returnValue === false || payload.stage === "failed") {
                    console.error("LuneOSFeeds: could not delete " + step.file + ": " + JSON.stringify(payload));
                    next(false);
                } else if (payload.stage === "completed") {
                    next(true);
                }
            }, step.file, step.name);
        } else {
            console.log("LuneOSFeeds: turning off " + step.file + ", a feed no longer offered");
            preware.IPKGService.setConfigFileState(function (payload) {
                next(!!payload && payload.returnValue !== false);
            }, step.file, false);
        }
    },
    gotConfigs: function (callback, payload) {
        var existing = {}, todo = [], i, c;
        if (!payload || !payload.configs) {
            console.error("LuneOSFeeds: cannot list the feeds, trying again at the next start: " + JSON.stringify(payload));
            callback(false);
            return;
        }
        for (i = 0; i < payload.configs.length; i += 1) {
            existing[payload.configs[i].config] = payload.configs[i];
        }
        for (i = 0; i < this.feeds.length; i += 1) {
            c = existing[this.feeds[i].config];
            if (!c) {
                todo.push({feed: this.feeds[i], add: true});
            } else if (!c.enabled && !preware.IPKGService.isOwnConfig(c.config)) {
                // a feed LuneOS ships, which it has turned off: turn it on.
                // Feeds Preware 2 added before (the setting can be lost with the
                // cookies) are left as they are.
                todo.push({feed: this.feeds[i], add: false});
            }
        }
        this.setUpNext(todo, 0, true, callback);
    },
    setUpNext: function (todo, index, allDone, callback) {
        var self = this, step = todo[index], finished = false,
            next = function (done) {
                if (finished) {
                    return;
                }
                finished = true;
                self.setUpNext(todo, index + 1, allDone && done, callback);
            };

        if (!step) {
            if (allDone) {
                preware.PrefCookie.put("luneosFeedsSetUp", true);
            }
            callback(todo.length > 0);
            return;
        }

        if (step.add) {
            console.log("LuneOSFeeds: adding " + step.feed.config);
            preware.IPKGService.addConfig(function (payload) {
                if (!payload || payload.returnValue === false || payload.stage === "failed") {
                    console.error("LuneOSFeeds: could not add " + step.feed.config + ": " + JSON.stringify(payload));
                    next(false);
                } else if (payload.stage === "completed") {
                    next(true);
                }
            }, step.feed.config, step.feed.name, step.feed.url, step.feed.gzip);
        } else {
            console.log("LuneOSFeeds: turning on " + step.feed.config);
            preware.IPKGService.setConfigState(function (payload) {
                next(!!payload && payload.returnValue !== false);
            }, step.feed.config, true);
        }
    }
});
